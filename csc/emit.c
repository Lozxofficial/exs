// Bytecode emission: instructions with operand stack tracking, labels,
// local variables.
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "gen.h"

Ctx *ctx;
bool dry;
int dry_errors;

static Code *C(void) {
    return ctx->code;
}

static void grow(int n) {
    Code *c = C();
    if (c->len + n > c->cap) {
        while (c->len + n > c->cap) c->cap = c->cap ? c->cap * 2 : 256;
        c->buf = xrealloc(c->buf, c->cap);
    }
}

void emit_u1(int v) {
    grow(1);
    C()->buf[C()->len++] = v;
}
void emit_u2(int v) {
    emit_u1(v >> 8);
    emit_u1(v);
}

void stack_adj(int n) {
    Code *c = C();
    c->stack += n;
    if (c->stack < 0) c->stack = 0; // after an unreachable point
    if (c->stack > c->max_stack) c->max_stack = c->stack;
}

// stack effect of simple opcodes
static int effect(int o) {
    if (o == ACONST_NULL || (o >= ICONST_M1 && o <= 8) || o == FCONST_0 || o == 12 || o == 13) return 1;
    if (o == LCONST_0 || o == LCONST_1 || o == DCONST_0 || o == DCONST_1) return 2;
    switch (o) {
    case IALOAD: case FALOAD: case AALOAD: case BALOAD: case CALOAD: case SALOAD: return -1;
    case LALOAD: case DALOAD: return 0;
    case IASTORE: case FASTORE: case AASTORE: case BASTORE: case CASTORE: case SASTORE: return -3;
    case LASTORE: case DASTORE: return -4;
    case POP: return -1;
    case POP2: return -2;
    case DUP: case DUP_X1: case DUP_X2: return 1;
    case DUP2: case DUP2_X1: case DUP2_X2: return 2;
    case SWAP: return 0;
    case IADD: case ISUB: case IMUL: case IDIV: case IREM: case ISHL: case ISHR: case IUSHR:
    case IAND: case IOR: case IXOR: case FADD: case 102: case 106: case 110: case 114: return -1;
    case LADD: case 101: case 105: case 109: case 113: case LAND: case LOR: case LXOR:
    case DADD: case 103: case 107: case 111: case 115: return -2;
    case LSHL: case LSHR: case LUSHR: return -1;
    case INEG: case 117: case 118: case 119: return 0;
    case I2L: case I2D: case F2L: case F2D: return 1;
    case L2I: case L2F: case D2I: case D2F: return -1;
    case I2F: case F2I: case L2D: case D2L: case I2B: case I2C: case I2S: return 0;
    case LCMP: case DCMPL: case DCMPG: return -3;
    case FCMPL: case FCMPG: return -1;
    case IRETURN: case FRETURN: case ARETURN: return -1;
    case LRETURN: case DRETURN: return -2;
    case RETURN: return 0;
    case ARRAYLENGTH: return 0;
    case ATHROW: return -1;
    case NOP: return 0;
    }
    return 0;
}

void op(int o) {
    emit_u1(o);
    stack_adj(effect(o));
    if (o == ATHROW || (o >= IRETURN && o <= RETURN)) {
        C()->reachable = false;
        C()->stack = 0;
    }
}

void op1(int o, int a) {
    emit_u1(o);
    emit_u1(a);
    if (o == BIPUSH) stack_adj(1);
    else if (o == LDC) stack_adj(1);
    else if (o == NEWARRAY) stack_adj(0);
}

void op2(int o, int a) {
    emit_u1(o);
    emit_u2(a);
    switch (o) {
    case SIPUSH: case LDC_W: stack_adj(1); break;
    case LDC2_W: stack_adj(2); break;
    case NEW: stack_adj(1); break;
    case ANEWARRAY: case CHECKCAST: case INSTANCEOF: break;
    }
}

void line_number(int line) {
    if (dry || line <= 0) return;
    Code *c = C();
    if (c->nlines && c->lines[c->nlines - 1].line == line) return;
    if (c->nlines && c->lines[c->nlines - 1].pc == c->len) {
        c->lines[c->nlines - 1].line = line;
        return;
    }
    if (c->nlines == c->linecap) {
        c->linecap = c->linecap ? c->linecap * 2 : 16;
        c->lines = xrealloc(c->lines, c->linecap * sizeof *c->lines);
    }
    c->lines[c->nlines].pc = c->len;
    c->lines[c->nlines].line = line;
    c->nlines++;
}

ClassWriter *cur_cw(void);
#define CW (C()->cw)

void push_int(int64_t v) {
    int32_t i = (int32_t)v;
    if (i >= -1 && i <= 5) op(ICONST_0 + i);
    else if (i >= -128 && i <= 127) op1(BIPUSH, i & 0xFF);
    else if (i >= -32768 && i <= 32767) op2(SIPUSH, i & 0xFFFF);
    else {
        int k = dry ? 1 : cp_int(CW, i);
        if (k < 256) op1(LDC, k);
        else op2(LDC_W, k);
    }
}

void push_long(int64_t v) {
    if (v == 0 || v == 1) op(LCONST_0 + (int)v);
    else op2(LDC2_W, dry ? 1 : cp_long(CW, v));
}

void push_double(double v) {
    if (v == 0 && !__builtin_signbit(v)) op(DCONST_0);
    else if (v == 1) op(DCONST_1);
    else op2(LDC2_W, dry ? 1 : cp_double(CW, v));
}

void push_float(float v) {
    if (v == 0 && !__builtin_signbit(v)) op(FCONST_0);
    else if (v == 1) op(FCONST_0 + 1);
    else if (v == 2) op(FCONST_0 + 2);
    else {
        int k = dry ? 1 : cp_float(CW, v);
        if (k < 256) op1(LDC, k);
        else op2(LDC_W, k);
    }
}

void push_string(const char *s, int len) {
    int k = dry ? 1 : cp_string(CW, s, len);
    if (k < 256) op1(LDC, k);
    else op2(LDC_W, k);
}

Label *new_label(void) {
    Label *l = xcalloc(1, sizeof(Label));
    l->stack = -1;
    return l;
}

void jump(int o, Label *l) {
    Code *c = C();
    // conditional jumps pop their operands first
    if (o >= IFEQ && o <= IFLE) stack_adj(-1);
    else if (o >= IF_ICMPEQ && o <= IF_ACMPNE) stack_adj(-2);
    else if (o == IFNULL || o == IFNONNULL) stack_adj(-1);
    if (l->stack < 0) l->stack = c->stack;
    if (l->placed) {
        emit_u1(o);
        emit_u2((l->pos - (c->len - 1)) & 0xFFFF);
    } else {
        if (l->nrefs == l->cap) {
            l->cap = l->cap ? l->cap * 2 : 4;
            l->refs = xrealloc(l->refs, l->cap * sizeof(int));
        }
        l->refs[l->nrefs++] = c->len;
        emit_u1(o);
        emit_u2(0);
    }
    if (o == GOTO) {
        c->reachable = false;
        c->stack = 0;
    }
}

void place(Label *l) {
    Code *c = C();
    l->pos = c->len;
    l->placed = true;
    for (int i = 0; i < l->nrefs; i++) {
        int at = l->refs[i];
        int off = l->pos - at;
        c->buf[at + 1] = off >> 8;
        c->buf[at + 2] = off;
    }
    if (!c->reachable) {
        c->stack = l->stack >= 0 ? l->stack : 0;
        c->reachable = l->nrefs > 0;
    }
    if (l->stack < 0) l->stack = c->stack;
}

int slots(Type *t) {
    return t->kind == T_VOID ? 0 : is_wide(t) ? 2 : 1;
}

static int load_op(Type *t) {
    if (t->kind == T_ARRAY || t->kind == T_CLASS || t->kind == T_TVAR || t->kind == T_NULL) return ALOAD;
    if (t->kind == T_LONG || t->kind == T_ULONG) return LLOAD;
    if (t->kind == T_FLOAT) return FLOAD;
    if (t->kind == T_DOUBLE || t->kind == T_DECIMAL) return DLOAD;
    return ILOAD;
}

void load_slot(Type *t, int slot) {
    int o = load_op(t);
    if (slot <= 3) emit_u1(o == ILOAD ? 26 + slot : o == LLOAD ? 30 + slot : o == FLOAD ? 34 + slot : o == DLOAD ? 38 + slot : 42 + slot);
    else if (slot < 256) {
        emit_u1(o);
        emit_u1(slot);
    } else {
        emit_u1(196);
        emit_u1(o);
        emit_u2(slot);
    }
    stack_adj(slots(t));
}

void store_slot(Type *t, int slot) {
    int o = load_op(t) + (ISTORE - ILOAD);
    if (slot <= 3) emit_u1(o == ISTORE ? 59 + slot : o == LSTORE ? 63 + slot : o == FSTORE ? 67 + slot : o == DSTORE ? 71 + slot : 75 + slot);
    else if (slot < 256) {
        emit_u1(o);
        emit_u1(slot);
    } else {
        emit_u1(196);
        emit_u1(o);
        emit_u2(slot);
    }
    stack_adj(-slots(t));
}

int alloc_slot(Type *t) {
    Code *c = C();
    int s = c->max_locals;
    c->max_locals += is_wide(t) ? 2 : 1;
    return s;
}

static bool name_captured(const char *name) {
    for (int i = 0; i < ctx->captured.len; i++)
        if (!strcmp(ctx->captured.data[i], name)) return true;
    return false;
}

Local *add_local(const char *name, Type *t) {
    Local *l = xcalloc(1, sizeof(Local));
    l->name = (char *)name;
    l->type = t;
    l->depth = ctx->depth;
    if (name && name_captured(name)) {
        l->boxed = true;
        l->slot = alloc_slot(ty_object);
    } else l->slot = alloc_slot(t);
    vpush(ctx->locals, l);
    return l;
}

Local *temp_local(Type *t) {
    Local *l = xcalloc(1, sizeof(Local));
    l->type = t;
    l->slot = alloc_slot(t);
    return l;
}

// The cell of a boxed local is a one-element array of the local's type.
void load_local(Local *l) {
    if (l->boxed) {
        load_slot(array_of(l->type), l->slot);
        op(ICONST_0);
        op_aload(l->type);
        return;
    }
    load_slot(l->type, l->slot);
}

// value on the stack -> local
void store_local(Local *l) {
    if (l->boxed) {
        // value ; cell -> cell 0 value
        load_slot(array_of(l->type), l->slot);
        if (is_wide(l->type)) {
            op(DUP_X2);
            op(POP);
        } else op(SWAP);
        op(ICONST_0);
        if (is_wide(l->type)) {
            op(DUP_X2);
            op(POP);
        } else op(SWAP);
        op_astore(l->type);
        return;
    }
    store_slot(l->type, l->slot);
}

// Lambdas and local functions see the enclosing method's locals only
// through their captures, which are locals of their own.
Local *find_local(const char *name, Ctx **where) {
    for (int i = ctx->locals.len - 1; i >= 0; i--)
        if (ctx->locals.data[i]->name && !strcmp(ctx->locals.data[i]->name, name)) {
            if (where) *where = ctx;
            return ctx->locals.data[i];
        }
    return NULL;
}

// A new named local; a captured one gets its cell.
Local *new_var(const char *name, Type *t) {
    Local *l = add_local(name, t);
    if (l->boxed) {
        push_int(1);
        op_newarray(t);
        store_slot(array_of(t), l->slot);
    }
    return l;
}

void push_scope(void) {
    ctx->depth++;
}

void pop_scope(void) {
    while (ctx->locals.len && ctx->locals.data[ctx->locals.len - 1]->depth >= ctx->depth) ctx->locals.len--;
    ctx->depth--;
}

char *internal_name(Type *t) {
    if (t->kind == T_ARRAY) return descriptor(t);
    if (t->kind == T_TVAR) return internal_name(erasure(t));
    if (t->kind == T_CLASS || t->kind == T_ENUM) return t->cls->name;
    return "java/lang/Object";
}

void op_class(int o, Type *t) {
    op2(o, dry ? 1 : cp_class(CW, internal_name(t)));
}

void checkcast(Type *t) {
    t = erasure(t);
    if (t == ty_object) return;
    op_class(CHECKCAST, t);
}

static int desc_slots(const char *d, int *ret) {
    int n = 0;
    d++;
    while (*d != ')') {
        if (*d == 'J' || *d == 'D') n += 2, d++;
        else {
            n++;
            while (*d == '[') d++;
            if (*d == 'L') d = strchr(d, ';');
            d++;
        }
    }
    d++;
    *ret = *d == 'V' ? 0 : (*d == 'J' || *d == 'D') ? 2 : 1;
    return n;
}

static void do_invoke(int o, const char *cls, const char *name, const char *desc, bool iface) {
    int ret, n = desc_slots(desc, &ret);
    int k = dry ? 1 : cp_method(CW, cls, name, desc, iface);
    emit_u1(o);
    emit_u2(k);
    if (o == INVOKEINTERFACE) {
        emit_u1(n + 1);
        emit_u1(0);
    }
    stack_adj(-n - (o == INVOKESTATIC ? 0 : 1) + ret);
}

void invoke_static(const char *cls, const char *name, const char *desc) {
    Class *c = find_class(cls);
    do_invoke(INVOKESTATIC, cls, name, desc, c && (c->flags & C_INTERFACE));
}
void invoke_virtual(const char *cls, const char *name, const char *desc) {
    do_invoke(INVOKEVIRTUAL, cls, name, desc, false);
}
void invoke_iface(const char *cls, const char *name, const char *desc) {
    do_invoke(INVOKEINTERFACE, cls, name, desc, true);
}
void invoke_special(const char *cls, const char *name, const char *desc) {
    do_invoke(INVOKESPECIAL, cls, name, desc, false);
}

void invoke(Method *m, bool special) {
    const char *d = method_desc(m);
    Class *c = m->owner;
    load_members(c);
    if (m->is_static) do_invoke(INVOKESTATIC, c->name, m->jname, d, c->flags & C_INTERFACE);
    else if (m->is_ctor || special || m->is_private)
        do_invoke(INVOKESPECIAL, c->name, m->jname, d, c->flags & C_INTERFACE);
    else if (c->flags & C_INTERFACE) do_invoke(INVOKEINTERFACE, c->name, m->jname, d, true);
    else do_invoke(INVOKEVIRTUAL, c->name, m->jname, d, false);
}

void get_field(Field *f) {
    int k = dry ? 1 : cp_field(CW, f->owner->name, f->jname, descriptor(f->type));
    emit_u1(f->is_static ? GETSTATIC : GETFIELD);
    emit_u2(k);
    stack_adj(slots(f->type) - (f->is_static ? 0 : 1));
}

void put_field(Field *f) {
    int k = dry ? 1 : cp_field(CW, f->owner->name, f->jname, descriptor(f->type));
    emit_u1(f->is_static ? PUTSTATIC : PUTFIELD);
    emit_u2(k);
    stack_adj(-slots(f->type) - (f->is_static ? 0 : 1));
}

void op_aload(Type *e) {
    switch (erasure(e)->kind) {
    case T_BOOL: case T_SBYTE: op(BALOAD); break;
    case T_BYTE:
        op(BALOAD);
        push_int(255);
        op(IAND);
        break;
    case T_CHAR: case T_USHORT: op(CALOAD); break;
    case T_SHORT: op(SALOAD); break;
    case T_INT: case T_UINT: case T_ENUM: op(IALOAD); break;
    case T_LONG: case T_ULONG: op(LALOAD); break;
    case T_FLOAT: op(FALOAD); break;
    case T_DOUBLE: case T_DECIMAL: op(DALOAD); break;
    default: op(AALOAD);
    }
}

void op_astore(Type *e) {
    switch (erasure(e)->kind) {
    case T_BOOL: case T_SBYTE: case T_BYTE: op(BASTORE); break;
    case T_CHAR: case T_USHORT: op(CASTORE); break;
    case T_SHORT: op(SASTORE); break;
    case T_INT: case T_UINT: case T_ENUM: op(IASTORE); break;
    case T_LONG: case T_ULONG: op(LASTORE); break;
    case T_FLOAT: op(FASTORE); break;
    case T_DOUBLE: case T_DECIMAL: op(DASTORE); break;
    default: op(AASTORE);
    }
}

void op_newarray(Type *e) {
    e = erasure(e);
    int code = 0;
    switch (e->kind) {
    case T_BOOL: code = 4; break;
    case T_CHAR: case T_USHORT: code = 5; break;
    case T_FLOAT: code = 6; break;
    case T_DOUBLE: case T_DECIMAL: code = 7; break;
    case T_SBYTE: case T_BYTE: code = 8; break;
    case T_SHORT: code = 9; break;
    case T_INT: case T_UINT: case T_ENUM: code = 10; break;
    case T_LONG: case T_ULONG: code = 11; break;
    }
    if (code) op1(NEWARRAY, code);
    else op_class(ANEWARRAY, e);
}

void op_return(Type *t) {
    switch (load_op(t)) {
    case ILOAD: op(t->kind == T_VOID ? RETURN : IRETURN); break;
    case LLOAD: op(LRETURN); break;
    case FLOAD: op(FRETURN); break;
    case DLOAD: op(DRETURN); break;
    default: op(ARETURN);
    }
}

void op_pop(Type *t) {
    if (t->kind == T_VOID) return;
    op(is_wide(t) ? POP2 : POP);
}

void op_dup(Type *t) {
    op(is_wide(t) ? DUP2 : DUP);
}

void type_error(int line, const char *f, ...) {
    if (dry) {
        dry_errors++;
        if (getenv("CSC_DEBUG")) {
            va_list ap;
            va_start(ap, f);
            fprintf(stderr, "  (dry %d) ", line);
            vfprintf(stderr, f, ap);
            fputc('\n', stderr);
            va_end(ap);
        }
        return;
    }
    va_list ap;
    va_start(ap, f);
    char buf[1024];
    vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    error_at(line, "%s", buf);
}
