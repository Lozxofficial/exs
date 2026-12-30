// x86-64 code generation: the syntax tree to GNU assembly (AT&T syntax).
//
// A simple stack machine: every expression leaves its value in %rax (or
// %xmm0 for floating point), and binary operators keep their left operand
// on the stack. Calls follow the System V AMD64 ABI, so code compiled here
// links with clang's and with exs's libc. The text is assembled by the
// shared assembler (user/as), so all of the x86-64 knowledge of cc lives in
// this file, and a back end for another architecture would sit beside it.
#include "cc.h"

#define GP_MAX 6
#define FP_MAX 8

static Str *out;
static int depth;
static Obj *current_fn;
static char *return_label;
static int label_count;

static char *argreg8[] = {"%dil", "%sil", "%dl", "%cl", "%r8b", "%r9b"};
static char *argreg16[] = {"%di", "%si", "%dx", "%cx", "%r8w", "%r9w"};
static char *argreg32[] = {"%edi", "%esi", "%edx", "%ecx", "%r8d", "%r9d"};
static char *argreg64[] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};

static void gen_expr(Node *node);
static void gen_stmt(Node *node);

__attribute__((format(printf, 1, 2))) static void println(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[1024];
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof(buf)) {
        char *big = malloc(n + 1);
        va_start(ap, fmt);
        vsnprintf(big, n + 1, fmt, ap);
        va_end(ap);
        str_add(out, big, n);
        free(big);
    } else {
        str_add(out, buf, n);
    }
    str_add(out, "\n", 1);
}

static int count(void) { return label_count++; }

int align_to(int n, int align) { return (n + align - 1) / align * align; }

static void push(void) {
    println("  push %%rax");
    depth++;
}

static void pop(char *arg) {
    println("  pop %s", arg);
    depth--;
}

static void pushf(void) {
    println("  sub $8, %%rsp");
    println("  movsd %%xmm0, (%%rsp)");
    depth++;
}

static void popf(int reg) {
    println("  movsd (%%rsp), %%xmm%d", reg);
    println("  add $8, %%rsp");
    depth--;
}

static bool fits_i32(int64_t v) { return v == (int32_t)v; }

// The register of a given size: reg("ax", 4) is %eax.
static char *sized_reg(const char *r64, int size) {
    static const char *names[][5] = {
        {"%rax", "%eax", "%ax", "%al"}, {"%rbx", "%ebx", "%bx", "%bl"}, {"%rcx", "%ecx", "%cx", "%cl"},
        {"%rdx", "%edx", "%dx", "%dl"}, {"%rsi", "%esi", "%si", "%sil"}, {"%rdi", "%edi", "%di", "%dil"},
        {"%rbp", "%ebp", "%bp", "%bpl"}, {"%rsp", "%esp", "%sp", "%spl"}, {"%r8", "%r8d", "%r8w", "%r8b"},
        {"%r9", "%r9d", "%r9w", "%r9b"}, {"%r10", "%r10d", "%r10w", "%r10b"}, {"%r11", "%r11d", "%r11w", "%r11b"},
        {"%r12", "%r12d", "%r12w", "%r12b"}, {"%r13", "%r13d", "%r13w", "%r13b"}, {"%r14", "%r14d", "%r14w", "%r14b"},
        {"%r15", "%r15d", "%r15w", "%r15b"},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        if (!strcmp(names[i][0], r64)) {
            switch (size) {
            case 8: return (char *)names[i][0];
            case 4: return (char *)names[i][1];
            case 2: return (char *)names[i][2];
            case 1: return (char *)names[i][3];
            }
        }
    error("internal error: register %s", r64);
}

static char *suffix(int size) { return size == 1 ? "b" : size == 2 ? "w" : size == 4 ? "l" : "q"; }

// The address of a global symbol in %rax.
static void load_symbol_addr(Obj *var) {
    if (var->is_tls) {
        println("  mov %%fs:0, %%rax");
        println("  add $%s@tpoff, %%rax", var->asm_name);
        return;
    }
    println("  lea %s(%%rip), %%rax", var->asm_name);
}

// Compute the address of an lvalue into %rax.
static void gen_addr(Node *node) {
    switch (node->kind) {
    case ND_VAR:
        if (node->var->ty->kind == TY_VLA) {
            println("  mov %d(%%rbp), %%rax", node->var->offset);
            return;
        }
        if (node->var->is_local) {
            println("  lea %d(%%rbp), %%rax", node->var->offset);
            return;
        }
        load_symbol_addr(node->var);
        return;
    case ND_DEREF:
        gen_expr(node->lhs);
        return;
    case ND_COMMA:
        gen_expr(node->lhs);
        gen_addr(node->rhs);
        return;
    case ND_MEMBER:
        gen_addr(node->lhs);
        if (node->member->offset) println("  add $%d, %%rax", node->member->offset);
        return;
    case ND_FUNCALL:
        if (node->ret_buffer) {
            gen_expr(node);
            return;
        }
        break;
    case ND_VLA_PTR:
        println("  lea %d(%%rbp), %%rax", node->var->offset);
        return;
    default:
        break;
    }
    if (node->ty && (node->ty->kind == TY_STRUCT || node->ty->kind == TY_UNION)) {
        // struct-valued expressions evaluate to their address
        gen_expr(node);
        return;
    }
    error_tok(node->tok, "not an lvalue");
}

// Load a value from where %rax is pointing to.
static void load(Type *ty) {
    switch (ty->kind) {
    case TY_ARRAY:
    case TY_STRUCT:
    case TY_UNION:
    case TY_FUNC:
    case TY_VLA:
        // the address is the value
        return;
    case TY_FLOAT:
        println("  movss (%%rax), %%xmm0");
        return;
    case TY_DOUBLE:
    case TY_LDOUBLE:
        println("  movsd (%%rax), %%xmm0");
        return;
    default:
        break;
    }
    if (ty->size == 1) println("  %s (%%rax), %%eax", ty->is_unsigned || ty->kind == TY_BOOL ? "movzbl" : "movsbl");
    else if (ty->size == 2) println("  %s (%%rax), %%eax", ty->is_unsigned ? "movzwl" : "movswl");
    else if (ty->size == 4) {
        if (ty->is_unsigned) println("  movl (%%rax), %%eax");
        else println("  movslq (%%rax), %%rax");
    } else println("  mov (%%rax), %%rax");
}

// Copy `size` bytes from (%rax) to (%rdi).
static void copy_bytes(int size, char *src, char *dst) {
    int i = 0;
    for (; i + 8 <= size; i += 8) {
        println("  mov %d(%s), %%r8", i, src);
        println("  mov %%r8, %d(%s)", i, dst);
    }
    for (; i + 4 <= size; i += 4) {
        println("  mov %d(%s), %%r8d", i, src);
        println("  mov %%r8d, %d(%s)", i, dst);
    }
    for (; i < size; i++) {
        println("  mov %d(%s), %%r8b", i, src);
        println("  mov %%r8b, %d(%s)", i, dst);
    }
}

static void store_rdi(Type *ty);

// Store %rax (or %xmm0) to the address on top of the stack.
static void store(Type *ty) {
    pop("%rdi");
    store_rdi(ty);
}

// Store %rax (or %xmm0) to the address in %rdi.
static void store_rdi(Type *ty) {
    switch (ty->kind) {
    case TY_STRUCT:
    case TY_UNION:
        copy_bytes(ty->size, "%rax", "%rdi");
        return;
    case TY_FLOAT:
        println("  movss %%xmm0, (%%rdi)");
        return;
    case TY_DOUBLE:
    case TY_LDOUBLE:
        println("  movsd %%xmm0, (%%rdi)");
        return;
    default:
        break;
    }
    if (ty->size == 1) println("  mov %%al, (%%rdi)");
    else if (ty->size == 2) println("  mov %%ax, (%%rdi)");
    else if (ty->size == 4) println("  mov %%eax, (%%rdi)");
    else println("  mov %%rax, (%%rdi)");
}

// Set ZF if the value is zero (NaN counts as non-zero).
static void cmp_zero(Type *ty) {
    switch (ty->kind) {
    case TY_FLOAT:
        println("  xorps %%xmm1, %%xmm1");
        println("  ucomiss %%xmm1, %%xmm0");
        println("  setne %%al");
        println("  setp %%cl");
        println("  or %%cl, %%al");
        println("  test %%al, %%al");
        return;
    case TY_DOUBLE:
    case TY_LDOUBLE:
        println("  xorpd %%xmm1, %%xmm1");
        println("  ucomisd %%xmm1, %%xmm0");
        println("  setne %%al");
        println("  setp %%cl");
        println("  or %%cl, %%al");
        println("  test %%al, %%al");
        return;
    default:
        break;
    }
    if (is_integer(ty) && ty->size <= 4) println("  cmp $0, %%eax");
    else println("  cmp $0, %%rax");
}

enum { I8, I16, I32, I64, U8, U16, U32, U64, F32, F64 };

static int get_type_id(Type *ty) {
    switch (ty->kind) {
    case TY_CHAR: return ty->is_unsigned ? U8 : I8;
    case TY_SHORT: return ty->is_unsigned ? U16 : I16;
    case TY_INT: return ty->is_unsigned ? U32 : I32;
    case TY_LONG: return ty->is_unsigned ? U64 : I64;
    case TY_ENUM: return ty->size == 8 ? (ty->is_unsigned ? U64 : I64) : (ty->is_unsigned ? U32 : I32);
    case TY_BOOL: return U8;
    case TY_FLOAT: return F32;
    case TY_DOUBLE:
    case TY_LDOUBLE: return F64;
    default: return U64;
    }
}

static char i32i8[] = "movsbl %al, %eax";
static char i32u8[] = "movzbl %al, %eax";
static char i32i16[] = "movswl %ax, %eax";
static char i32u16[] = "movzwl %ax, %eax";
static char i32f32[] = "cvtsi2ssl %eax, %xmm0";
static char i32i64[] = "movslq %eax, %rax";
static char i32f64[] = "cvtsi2sdl %eax, %xmm0";
static char u32f32[] = "mov %eax, %eax; cvtsi2ssq %rax, %xmm0";
static char u32i64[] = "mov %eax, %eax";
static char u32f64[] = "mov %eax, %eax; cvtsi2sdq %rax, %xmm0";
static char i64f32[] = "cvtsi2ssq %rax, %xmm0";
static char i64f64[] = "cvtsi2sdq %rax, %xmm0";
static char f32i8[] = "cvttss2sil %xmm0, %eax; movsbl %al, %eax";
static char f32u8[] = "cvttss2sil %xmm0, %eax; movzbl %al, %eax";
static char f32i16[] = "cvttss2sil %xmm0, %eax; movswl %ax, %eax";
static char f32u16[] = "cvttss2sil %xmm0, %eax; movzwl %ax, %eax";
static char f32i32[] = "cvttss2sil %xmm0, %eax";
static char f32u32[] = "cvttss2siq %xmm0, %rax";
static char f32i64[] = "cvttss2siq %xmm0, %rax";
static char f32f64[] = "cvtss2sd %xmm0, %xmm0";
static char f64i8[] = "cvttsd2sil %xmm0, %eax; movsbl %al, %eax";
static char f64u8[] = "cvttsd2sil %xmm0, %eax; movzbl %al, %eax";
static char f64i16[] = "cvttsd2sil %xmm0, %eax; movswl %ax, %eax";
static char f64u16[] = "cvttsd2sil %xmm0, %eax; movzwl %ax, %eax";
static char f64i32[] = "cvttsd2sil %xmm0, %eax";
static char f64u32[] = "cvttsd2siq %xmm0, %rax";
static char f64i64[] = "cvttsd2siq %xmm0, %rax";
static char f64f32[] = "cvtsd2ss %xmm0, %xmm0";
#define U64F 1 // u64 -> float/double: special
#define FU64 2 // float/double -> u64: special

static char *cast_table[][10] = {
    // i8    i16     i32     i64     u8     u16     u32     u64     f32     f64
    {NULL, NULL, NULL, i32i64, i32u8, i32u16, NULL, i32i64, i32f32, i32f64},             // i8
    {i32i8, NULL, NULL, i32i64, i32u8, i32u16, NULL, i32i64, i32f32, i32f64},            // i16
    {i32i8, i32i16, NULL, i32i64, i32u8, i32u16, NULL, i32i64, i32f32, i32f64},          // i32
    {i32i8, i32i16, NULL, NULL, i32u8, i32u16, NULL, NULL, i64f32, i64f64},              // i64
    {i32i8, NULL, NULL, i32i64, NULL, NULL, NULL, i32i64, i32f32, i32f64},               // u8
    {i32i8, i32i16, NULL, i32i64, i32u8, NULL, NULL, i32i64, i32f32, i32f64},            // u16
    {i32i8, i32i16, NULL, u32i64, i32u8, i32u16, NULL, u32i64, u32f32, u32f64},          // u32
    {i32i8, i32i16, NULL, NULL, i32u8, i32u16, NULL, NULL, NULL, NULL},                  // u64
    {f32i8, f32i16, f32i32, f32i64, f32u8, f32u16, f32u32, NULL, NULL, f32f64},          // f32
    {f64i8, f64i16, f64i32, f64i64, f64u8, f64u16, f64u32, NULL, f64f32, NULL},          // f64
};

static void emit_insns(char *s) {
    // the table entries are ';'-separated
    char *p = s;
    while (*p) {
        char *e = strchr(p, ';');
        int n = e ? (int)(e - p) : (int)strlen(p);
        while (*p == ' ') p++, n--;
        println("  %.*s", n, p);
        if (!e) break;
        p = e + 1;
    }
}

static void cast(Type *from, Type *to) {
    if (to->kind == TY_VOID) return;
    if (to->kind == TY_BOOL) {
        cmp_zero(from);
        println("  setne %%al");
        println("  movzbl %%al, %%eax");
        return;
    }
    int t1 = get_type_id(from);
    int t2 = get_type_id(to);
    if (t1 == U64 && (t2 == F32 || t2 == F64)) {
        // unsigned 64-bit to floating point: halve big values to keep them positive
        int c = count();
        char *cvt = t2 == F32 ? "cvtsi2ssq" : "cvtsi2sdq";
        char *add = t2 == F32 ? "addss" : "addsd";
        println("  test %%rax, %%rax");
        println("  js .L.cast.%d", c);
        println("  %s %%rax, %%xmm0", cvt);
        println("  jmp .L.cast.end.%d", c);
        println(".L.cast.%d:", c);
        println("  mov %%rax, %%rdi");
        println("  and $1, %%eax");
        println("  shr %%rdi");
        println("  or %%rax, %%rdi");
        println("  %s %%rdi, %%xmm0", cvt);
        println("  %s %%xmm0, %%xmm0", add);
        println(".L.cast.end.%d:", c);
        return;
    }
    if ((t1 == F32 || t1 == F64) && t2 == U64) {
        int c = count();
        if (t1 == F32) {
            println("  mov $0x5f000000, %%eax");
            println("  movd %%eax, %%xmm1");
            println("  ucomiss %%xmm1, %%xmm0");
        } else {
            println("  movabs $0x43e0000000000000, %%rax");
            println("  movq %%rax, %%xmm1");
            println("  ucomisd %%xmm1, %%xmm0");
        }
        char *cvt = t1 == F32 ? "cvttss2siq" : "cvttsd2siq";
        println("  jae .L.cast.%d", c);
        println("  %s %%xmm0, %%rax", cvt);
        println("  jmp .L.cast.end.%d", c);
        println(".L.cast.%d:", c);
        println("  %s %%xmm1, %%xmm0", t1 == F32 ? "subss" : "subsd");
        println("  %s %%xmm0, %%rax", cvt);
        println("  btc $63, %%rax");
        println(".L.cast.end.%d:", c);
        return;
    }
    if (cast_table[t1][t2]) emit_insns(cast_table[t1][t2]);
}

// Is the eightbyte [lo, hi) of ty made only of floating-point fields?
static bool has_flonum(Type *ty, int lo, int hi, int offset) {
    if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        if (!ty->members && ty->size > 0) return false; // an empty C++ class: one byte, an integer
        for (Member *mem = ty->members; mem; mem = mem->next)
            if (!has_flonum(mem->ty, lo, hi, offset + mem->offset)) return false;
        return true;
    }
    if (ty->kind == TY_ARRAY) {
        for (int i = 0; i < ty->array_len; i++)
            if (!has_flonum(ty->base, lo, hi, offset + ty->base->size * i)) return false;
        return true;
    }
    return offset < lo || hi <= offset || ty->kind == TY_FLOAT || ty->kind == TY_DOUBLE || ty->kind == TY_LDOUBLE;
}

static void push_struct(Type *ty) {
    int sz = align_to(ty->size, 8);
    println("  sub $%d, %%rsp", sz);
    depth += sz / 8;
    copy_bytes(ty->size, "%rax", "%rsp");
}

static void push_args2(Node *args, bool first_pass) {
    if (!args) return;
    push_args2(args->next, first_pass);
    if ((first_pass && !args->pass_by_stack) || (!first_pass && args->pass_by_stack)) return;
    gen_expr(args);
    switch (args->ty->kind) {
    case TY_STRUCT:
    case TY_UNION:
        push_struct(args->ty);
        break;
    case TY_FLOAT:
    case TY_DOUBLE:
    case TY_LDOUBLE:
        pushf();
        break;
    default:
        push();
    }
}

// Push arguments: the ones passed on the stack first (last to first), then
// the register ones, which are popped into registers just before the call.
static int push_args(Node *node) {
    int stack = 0, gp = 0, fp = 0;
    if (node->ret_buffer && node->ty->size > 16) gp++;

    for (Node *arg = node->args; arg; arg = arg->next) {
        Type *ty = arg->ty;
        arg->pass_by_stack = false;
        switch (ty->kind) {
        case TY_STRUCT:
        case TY_UNION:
            if (ty->size > 16) {
                arg->pass_by_stack = true;
                stack += align_to(ty->size, 8) / 8;
            } else {
                bool fp1 = has_flonum(ty, 0, 8, 0);
                bool fp2 = ty->size > 8 && has_flonum(ty, 8, 16, 0);
                int nfp = fp1 + (ty->size > 8 ? fp2 : 0);
                int ngp = !fp1 + (ty->size > 8 ? !fp2 : 0);
                if (fp + nfp <= FP_MAX && gp + ngp <= GP_MAX) {
                    fp += nfp;
                    gp += ngp;
                } else {
                    arg->pass_by_stack = true;
                    stack += align_to(ty->size, 8) / 8;
                }
            }
            break;
        case TY_FLOAT:
        case TY_DOUBLE:
        case TY_LDOUBLE:
            if (fp++ >= FP_MAX) {
                arg->pass_by_stack = true;
                stack++;
            }
            break;
        default:
            if (gp++ >= GP_MAX) {
                arg->pass_by_stack = true;
                stack++;
            }
        }
    }

    if ((depth + stack) % 2 == 1) {
        println("  sub $8, %%rsp");
        depth++;
        stack++;
    }
    push_args2(node->args, true);
    push_args2(node->args, false);

    if (node->ret_buffer && node->ty->size > 16) {
        println("  lea %d(%%rbp), %%rax", node->ret_buffer->offset);
        push();
    }
    return stack;
}

static void copy_ret_buffer(Obj *var) {
    Type *ty = var->ty;
    int gp = 0, fp = 0;
    if (has_flonum(ty, 0, 8, 0)) {
        if (ty->size == 4) println("  movss %%xmm0, %d(%%rbp)", var->offset);
        else println("  movsd %%xmm0, %d(%%rbp)", var->offset);
        fp++;
    } else {
        for (int i = 0; i < MIN(8, ty->size); i++) {
            println("  mov %%al, %d(%%rbp)", var->offset + i);
            println("  shr $8, %%rax");
        }
        gp++;
    }
    if (ty->size > 8) {
        if (has_flonum(ty, 8, 16, 0)) {
            if (ty->size == 12) println("  movss %%xmm%d, %d(%%rbp)", fp, var->offset + 8);
            else println("  movsd %%xmm%d, %d(%%rbp)", fp, var->offset + 8);
        } else {
            char *reg1 = gp == 0 ? "%al" : "%dl";
            char *reg2 = gp == 0 ? "%rax" : "%rdx";
            for (int i = 8; i < MIN(16, ty->size); i++) {
                println("  mov %s, %d(%%rbp)", reg1, var->offset + i);
                println("  shr $8, %s", reg2);
            }
        }
    }
}

// Return a small struct in registers; %rax points to it.
static void copy_struct_reg(void) {
    Type *ty = current_fn->ty->return_ty;
    int gp = 0, fp = 0;
    println("  mov %%rax, %%rdi");
    if (has_flonum(ty, 0, 8, 0)) {
        if (ty->size == 4) println("  movss (%%rdi), %%xmm0");
        else println("  movsd (%%rdi), %%xmm0");
        fp++;
    } else {
        println("  mov $0, %%rax");
        for (int i = MIN(8, ty->size) - 1; i >= 0; i--) {
            println("  shl $8, %%rax");
            println("  mov %d(%%rdi), %%al", i);
        }
        gp++;
    }
    if (ty->size > 8) {
        if (has_flonum(ty, 8, 16, 0)) {
            if (ty->size == 12) println("  movss 8(%%rdi), %%xmm%d", fp);
            else println("  movsd 8(%%rdi), %%xmm%d", fp);
        } else {
            char *reg1 = gp == 0 ? "%al" : "%dl";
            char *reg2 = gp == 0 ? "%rax" : "%rdx";
            println("  mov $0, %s", reg2);
            for (int i = MIN(16, ty->size) - 1; i >= 8; i--) {
                println("  shl $8, %s", reg2);
                println("  mov %d(%%rdi), %s", i, reg1);
            }
        }
    }
}

// Return a big struct through the hidden pointer (the first parameter).
static void copy_struct_mem(void) {
    Type *ty = current_fn->ty->return_ty;
    Obj *var = current_fn->params;
    println("  mov %d(%%rbp), %%rdi", var->offset);
    copy_bytes(ty->size, "%rax", "%rdi");
    println("  mov %%rdi, %%rax");
}

static void builtin_alloca(void) {
    int c = count();
    println("  add $15, %%rdi");
    println("  and $-16, %%rdi");
    // move the temporaries pushed so far down by %rdi
    println("  mov %d(%%rbp), %%rcx", current_fn->alloca_bottom->offset);
    println("  sub %%rsp, %%rcx");
    println("  mov %%rsp, %%rax");
    println("  sub %%rdi, %%rsp");
    println("  mov %%rsp, %%rdx");
    println(".L.alloca.%d:", c);
    println("  cmp $0, %%rcx");
    println("  je .L.alloca.end.%d", c);
    println("  mov (%%rax), %%r8b");
    println("  mov %%r8b, (%%rdx)");
    println("  inc %%rdx");
    println("  inc %%rax");
    println("  dec %%rcx");
    println("  jmp .L.alloca.%d", c);
    println(".L.alloca.end.%d:", c);
    println("  mov %d(%%rbp), %%rax", current_fn->alloca_bottom->offset);
    println("  sub %%rdi, %%rax");
    println("  mov %%rax, %d(%%rbp)", current_fn->alloca_bottom->offset);
}

// The number of GP and FP registers the named parameters use, and the bytes on the stack.
static void param_regs(Obj *fn, int *gpp, int *fpp, int *stackp) {
    int gp = 0, fp = 0, stack = 0;
    for (Obj *var = fn->params; var; var = var->next) {
        Type *ty = var->ty;
        switch (ty->kind) {
        case TY_STRUCT:
        case TY_UNION:
            if (ty->size <= 16) {
                bool fp1 = has_flonum(ty, 0, 8, 0);
                bool fp2 = ty->size > 8 && has_flonum(ty, 8, 16, 0);
                int nfp = fp1 + (ty->size > 8 ? fp2 : 0);
                int ngp = !fp1 + (ty->size > 8 ? !fp2 : 0);
                if (fp + nfp <= FP_MAX && gp + ngp <= GP_MAX) {
                    fp += nfp;
                    gp += ngp;
                    continue;
                }
            }
            stack = align_to(stack, 8) + align_to(ty->size, 8);
            continue;
        case TY_FLOAT:
        case TY_DOUBLE:
        case TY_LDOUBLE:
            if (fp++ < FP_MAX) continue;
            fp = FP_MAX;
            break;
        default:
            if (gp++ < GP_MAX) continue;
            gp = GP_MAX;
        }
        stack += 8;
    }
    *gpp = gp;
    *fpp = fp;
    *stackp = stack;
}

// va_arg: the address of the next argument of type ty in %rax.
static void gen_va_arg(Node *node) {
    Type *ty = node->ty->base;
    gen_expr(node->lhs);
    println("  mov %%rax, %%rcx");
    int c = count();

    bool is_fp = is_flonum(ty);
    if ((ty->kind == TY_STRUCT || ty->kind == TY_UNION) && ty->size <= 16) {
        bool fp1 = has_flonum(ty, 0, 8, 0);
        bool fp2 = ty->size > 8 && has_flonum(ty, 8, 16, 0);
        int ngp = !fp1 + (ty->size > 8 ? !fp2 : 0);
        int nfp = fp1 + (ty->size > 8 ? fp2 : 0);
        Obj *tmp = node->var;
        // registers available?
        println("  movl (%%rcx), %%eax");
        println("  cmp $%d, %%eax", 48 - ngp * 8);
        println("  ja .L.va.stack.%d", c);
        println("  movl 4(%%rcx), %%eax");
        println("  cmp $%d, %%eax", 176 - nfp * 16);
        println("  ja .L.va.stack.%d", c);
        for (int i = 0; i < (ty->size > 8 ? 2 : 1); i++) {
            bool f = i == 0 ? fp1 : fp2;
            if (f) {
                println("  movl 4(%%rcx), %%eax");
                println("  add 16(%%rcx), %%rax");
                println("  mov (%%rax), %%rdx");
                println("  addl $16, 4(%%rcx)");
            } else {
                println("  movl (%%rcx), %%eax");
                println("  add 16(%%rcx), %%rax");
                println("  mov (%%rax), %%rdx");
                println("  addl $8, (%%rcx)");
            }
            println("  mov %%rdx, %d(%%rbp)", tmp->offset + i * 8);
        }
        println("  lea %d(%%rbp), %%rax", tmp->offset);
        println("  jmp .L.va.end.%d", c);
    } else if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
        // passed in memory
    } else if (is_fp) {
        println("  movl 4(%%rcx), %%eax");
        println("  cmp $160, %%eax");
        println("  ja .L.va.stack.%d", c);
        println("  add 16(%%rcx), %%rax");
        println("  addl $16, 4(%%rcx)");
        println("  jmp .L.va.end.%d", c);
    } else {
        println("  movl (%%rcx), %%eax");
        println("  cmp $40, %%eax");
        println("  ja .L.va.stack.%d", c);
        println("  add 16(%%rcx), %%rax");
        println("  addl $8, (%%rcx)");
        println("  jmp .L.va.end.%d", c);
    }
    println(".L.va.stack.%d:", c);
    println("  mov 8(%%rcx), %%rax");
    if (ty->align > 8) {
        println("  add $15, %%rax");
        println("  and $-16, %%rax");
    }
    println("  lea %d(%%rax), %%rdx", align_to(ty->size, 8));
    println("  mov %%rdx, 8(%%rcx)");
    println(".L.va.end.%d:", c);
}

// --- builtins ---

static void extend_rax(Type *ty) {
    if (is_flonum(ty) || ty->kind == TY_VOID) return;
    if (ty->size == 1) println("  %s %%al, %%eax", ty->is_unsigned || ty->kind == TY_BOOL ? "movzbl" : "movsbl");
    else if (ty->size == 2) println("  %s %%ax, %%eax", ty->is_unsigned ? "movzwl" : "movswl");
    else if (ty->size == 4 && !ty->is_unsigned) println("  movslq %%eax, %%rax");
    else if (ty->size == 4) println("  mov %%eax, %%eax");
}

static void gen_atomic(Node *node) {
    Node *ptr = node->args;
    int code = node->builtin;
    if (code == BI_FENCE) {
        println("  mfence");
        return;
    }
    Type *vt = ptr->ty->base;
    int sz = vt->size;
    if (sz != 1 && sz != 2 && sz != 4 && sz != 8) error_tok(node->tok, "unsupported atomic operand size");
    char *ax = sized_reg("%rax", sz), *dx = sized_reg("%rdx", sz), *cx = sized_reg("%rcx", sz),
         *si = sized_reg("%rsi", sz);

    switch (code) {
    case BI_ATOMIC_LOAD:
        gen_expr(ptr);
        load(vt);
        return;
    case BI_LOCK_RELEASE:
        gen_expr(ptr);
        println("  mov%s $0, (%%rax)", suffix(sz));
        return;
    case BI_ATOMIC_STORE:
    case BI_ATOMIC_XCHG:
        gen_expr(ptr->next);
        push();
        gen_expr(ptr);
        println("  mov %%rax, %%rdi");
        pop("%rax");
        println("  xchg %s, (%%rdi)", ax);
        if (code == BI_ATOMIC_XCHG) extend_rax(vt);
        return;
    case BI_ATOMIC_CAS: {
        // (ptr, expected*, desired, ...) -> bool
        Node *exp = ptr->next, *des = exp->next;
        gen_expr(des);
        push();
        gen_expr(exp);
        push();
        gen_expr(ptr);
        println("  mov %%rax, %%rdi");
        pop("%rsi");
        pop("%rdx");
        int c = count();
        println("  mov (%%rsi), %s", ax);
        println("  lock cmpxchg %s, (%%rdi)", dx);
        println("  sete %%cl");
        println("  je .L.cas.%d", c);
        println("  mov %s, (%%rsi)", ax);
        println(".L.cas.%d:", c);
        println("  movzbl %%cl, %%eax");
        return;
    }
    case BI_SYNC_VAL_CAS:
    case BI_SYNC_BOOL_CAS: {
        Node *old = ptr->next, *nw = old->next;
        gen_expr(nw);
        push();
        gen_expr(old);
        push();
        gen_expr(ptr);
        println("  mov %%rax, %%rdi");
        pop("%rax");
        pop("%rdx");
        println("  lock cmpxchg %s, (%%rdi)", dx);
        if (code == BI_SYNC_BOOL_CAS) {
            println("  sete %%al");
            println("  movzbl %%al, %%eax");
        } else {
            extend_rax(vt);
        }
        return;
    }
    default:
        break;
    }

    // read-modify-write
    gen_expr(ptr->next);
    push();
    gen_expr(ptr);
    println("  mov %%rax, %%rdi");
    pop("%rsi");
    if (code == BI_FETCH_ADD || code == BI_ADD_FETCH || code == BI_FETCH_SUB || code == BI_SUB_FETCH) {
        bool sub = code == BI_FETCH_SUB || code == BI_SUB_FETCH;
        if (sub) println("  neg %s", si);
        println("  mov %s, %s", si, ax);
        println("  lock xadd %s, (%%rdi)", ax);
        if (code == BI_ADD_FETCH || code == BI_SUB_FETCH) println("  add %s, %s", si, ax);
        extend_rax(vt);
        return;
    }
    char *op = (code == BI_FETCH_AND || code == BI_AND_FETCH) ? "and"
               : (code == BI_FETCH_OR || code == BI_OR_FETCH) ? "or"
                                                                : "xor";
    int c = count();
    println("  mov (%%rdi), %s", ax);
    println(".L.rmw.%d:", c);
    println("  mov %s, %s", ax, cx);
    println("  %s %s, %s", op, si, cx);
    println("  lock cmpxchg %s, (%%rdi)", cx);
    println("  jne .L.rmw.%d", c);
    if (code == BI_AND_FETCH || code == BI_OR_FETCH || code == BI_XOR_FETCH) println("  mov %s, %s", cx, ax);
    extend_rax(vt);
}

static void gen_builtin(Node *node) {
    int code = node->builtin;
    if (code >= BI_ATOMIC_LOAD) {
        gen_atomic(node);
        return;
    }
    Node *arg = node->args;
    switch (code) {
    case BI_FRAME_ADDRESS:
        println("  mov %%rbp, %%rax");
        return;
    case BI_RETURN_ADDRESS:
        println("  mov 8(%%rbp), %%rax");
        return;
    default:
        break;
    }
    gen_expr(arg);
    switch (code) {
    case BI_BSWAP16:
        println("  rol $8, %%ax");
        println("  movzwl %%ax, %%eax");
        return;
    case BI_BSWAP32: println("  bswap %%eax"); return;
    case BI_BSWAP64: println("  bswap %%rax"); return;
    case BI_CLZ:
        println("  bsr %%eax, %%eax");
        println("  xor $31, %%eax");
        return;
    case BI_CLZL:
        println("  bsr %%rax, %%rax");
        println("  xor $63, %%eax");
        return;
    case BI_CTZ: println("  bsf %%eax, %%eax"); return;
    case BI_CTZL: println("  bsf %%rax, %%rax"); return;
    case BI_FFS:
    case BI_FFSL:
        println("  mov $-1, %%edx");
        if (code == BI_FFS) println("  bsf %%eax, %%eax");
        else println("  bsf %%rax, %%rax");
        println("  cmovz %%edx, %%eax");
        println("  inc %%eax");
        return;
    case BI_POPCOUNT:
    case BI_POPCOUNTL: {
        // no popcnt instruction assumed: the classic bit trick
        int c = count();
        println("  xor %%edx, %%edx");
        if (code == BI_POPCOUNT) println("  mov %%eax, %%eax");
        println(".L.pop.%d:", c);
        println("  test %%rax, %%rax");
        println("  je .L.pop.end.%d", c);
        println("  lea -1(%%rax), %%rcx");
        println("  and %%rcx, %%rax");
        println("  inc %%edx");
        println("  jmp .L.pop.%d", c);
        println(".L.pop.end.%d:", c);
        println("  mov %%edx, %%eax");
        return;
    }
    case BI_SQRT:
        if (node->ty->kind == TY_FLOAT) println("  sqrtss %%xmm0, %%xmm0");
        else println("  sqrtsd %%xmm0, %%xmm0");
        return;
    case BI_FABS:
        if (node->ty->kind == TY_FLOAT) {
            println("  mov $0x7fffffff, %%eax");
            println("  movd %%eax, %%xmm1");
            println("  andps %%xmm1, %%xmm0");
        } else {
            println("  movabs $0x7fffffffffffffff, %%rax");
            println("  movq %%rax, %%xmm1");
            println("  andpd %%xmm1, %%xmm0");
        }
        return;
    default:
        break;
    }
    // classification of a float or double in %xmm0
    bool f = arg->ty->kind == TY_FLOAT;
    if (f) {
        println("  movd %%xmm0, %%eax");
        println("  movslq %%eax, %%rax");
    } else {
        println("  movq %%xmm0, %%rax");
    }
    int ebits = f ? 8 : 11, mbits = f ? 23 : 52;
    int64_t sign = f ? (int64_t)0x80000000LL : INT64_MIN;
    switch (code) {
    case BI_SIGNBIT:
        if (f) println("  shr $31, %%eax");
        else println("  shr $63, %%rax");
        if (f) println("  and $1, %%eax");
        return;
    case BI_ISNAN:
    case BI_ISINF:
    case BI_ISFINITE:
    case BI_ISINF_SIGN: {
        // e = exponent bits, m = mantissa bits
        if (f) println("  mov %%eax, %%eax");
        println("  mov %%rax, %%r8");
        println("  shr $%d, %%rax", mbits);
        println("  and $%d, %%eax", (1 << ebits) - 1);
        println("  movabs $%lld, %%rcx", (long long)((1LL << mbits) - 1));
        println("  and %%r8, %%rcx");
        if (code == BI_ISFINITE) {
            println("  cmp $%d, %%eax", (1 << ebits) - 1);
            println("  setne %%al");
            println("  movzbl %%al, %%eax");
            return;
        }
        println("  cmp $%d, %%eax", (1 << ebits) - 1);
        println("  sete %%al");
        println("  test %%rcx, %%rcx");
        println("  %s %%cl", code == BI_ISNAN ? "setne" : "sete");
        println("  and %%cl, %%al");
        println("  movzbl %%al, %%eax");
        if (code == BI_ISINF_SIGN) {
            // -1 for -inf
            int c = count();
            println("  test %%eax, %%eax");
            println("  je .L.isinf.%d", c);
            println("  movabs $%lld, %%rcx", (long long)sign);
            if (f) println("  shl $32, %%r8");
            println("  test %%rcx, %%r8");
            println("  je .L.isinf.%d", c);
            println("  mov $-1, %%eax");
            println(".L.isinf.%d:", c);
        }
        return;
    }
    }
    error_tok(node->tok, "internal error: builtin %d", code);
}

// --- inline assembly ---

static char *gp_regs[] = {"%rax", "%rbx", "%rcx", "%rdx", "%rsi", "%rdi", "%r8", "%r9", "%r10", "%r11",
                          "%r12", "%r13", "%r14", "%r15"};
static char *free_order[] = {"%rax", "%rcx", "%rdx", "%rsi", "%rdi", "%r8", "%r9", "%r10", "%r11"};

static char *fixed_reg(char c) {
    switch (c) {
    case 'a': return "%rax";
    case 'b': return "%rbx";
    case 'c': return "%rcx";
    case 'd': return "%rdx";
    case 'S': return "%rsi";
    case 'D': return "%rdi";
    }
    return NULL;
}

static bool is_mem_constraint(char *c) {
    bool mem = false, reg = false;
    for (; *c; c++) {
        if (*c == 'm' || *c == 'o' || *c == 'V' || *c == 'Q') mem = true;
        if (*c == 'r' || *c == 'q' || *c == 'g' || *c == 'x' || fixed_reg(*c) || isdigit((unsigned char)*c)) reg = true;
    }
    return mem && !reg;
}

static bool is_imm_constraint(char *c, Node *e) {
    for (; *c; c++)
        if ((*c == 'i' || *c == 'n' || *c == 'I' || *c == 'J' || *c == 'K' || *c == 'N' || *c == 'e' || *c == 'Z' ||
             *c == 'g') &&
            is_const_expr(e))
            return true;
    return false;
}

typedef struct {
    int kind; // 0 gp reg, 1 xmm, 2 st0, 3 st1, 4 memory (address in reg), 5 immediate
    char *reg;
    int xmm;
    int64_t imm;
    int size;
} AsmLoc;

static char *reg_name64(char *r) {
    // normalize the name in a clobber list ("rcx", "%ecx", "cx") to its 64-bit name
    static char buf[16];
    if (*r == '%') r++;
    static const char *alias[][4] = {
        {"rax", "eax", "ax", "al"}, {"rbx", "ebx", "bx", "bl"}, {"rcx", "ecx", "cx", "cl"}, {"rdx", "edx", "dx", "dl"},
        {"rsi", "esi", "si", "sil"}, {"rdi", "edi", "di", "dil"},
    };
    for (size_t i = 0; i < sizeof(alias) / sizeof(*alias); i++)
        for (int j = 0; j < 4; j++)
            if (!strcmp(r, alias[i][j])) {
                snprintf(buf, sizeof(buf), "%%%s", alias[i][0]);
                return buf;
            }
    if (r[0] == 'r' && isdigit((unsigned char)r[1])) {
        int n = atoi(r + 1);
        snprintf(buf, sizeof(buf), "%%r%d", n);
        return buf;
    }
    return NULL;
}

static void gen_asm(Node *node) {
    AsmStmt *as = node->asm_stmt;
    if (as->nouts < 0) {
        // basic asm: the template as it is
        println("  %s", as->templ);
        return;
    }
    int n = as->nouts + as->nins;
    AsmLoc *loc = xcalloc(n ? n : 1, sizeof(AsmLoc));
    AsmOperand **ops = xcalloc(n ? n : 1, sizeof(AsmOperand *));
    for (int i = 0; i < as->nouts; i++) ops[i] = &as->outs[i];
    for (int i = 0; i < as->nins; i++) ops[as->nouts + i] = &as->ins[i];

    bool used[16] = {0};
    bool xmm_used[16] = {0};
    bool save[16] = {0};
#define REGIDX(r)                                                     \
    ({                                                                \
        int _i = -1;                                                  \
        for (int _k = 0; _k < 14; _k++)                               \
            if (!strcmp(gp_regs[_k], (r))) _i = _k;                    \
        _i;                                                           \
    })
    for (int i = 0; i < as->clobbers.len; i++) {
        char *r = reg_name64(as->clobbers.data[i]);
        if (r) {
            int k = REGIDX(r);
            if (k >= 0) used[k] = true;
        } else if (!strncmp(as->clobbers.data[i], "xmm", 3) || !strncmp(as->clobbers.data[i], "%xmm", 4)) {
            char *p = strstr(as->clobbers.data[i], "xmm") + 3;
            xmm_used[atoi(p) & 15] = true;
        }
    }

    // fixed registers first
    for (int i = 0; i < n; i++) {
        AsmOperand *op = ops[i];
        Type *ty = op->expr->ty;
        loc[i].size = ty->size > 8 ? 8 : ty->size;
        char *c = op->constraint;
        if (isdigit((unsigned char)*c)) continue;
        if (is_imm_constraint(c, op->expr) && i >= as->nouts) {
            loc[i].kind = 5;
            loc[i].imm = eval(op->expr);
            continue;
        }
        if (strchr(c, 't')) {
            loc[i].kind = 2;
            continue;
        }
        if (strchr(c, 'u')) {
            loc[i].kind = 3;
            continue;
        }
        char *fr = NULL;
        for (char *p = c; *p; p++)
            if (fixed_reg(*p)) fr = fixed_reg(*p);
        if (!fr && op->expr->kind == ND_VAR && op->expr->var->asm_reg && (strchr(c, 'r') || strchr(c, 'g')))
            fr = reg_name64(op->expr->var->asm_reg);
        if (fr) {
            loc[i].kind = 0;
            loc[i].reg = fr;
            used[REGIDX(fr)] = true;
        }
    }
    // then the rest
    for (int i = 0; i < n; i++) {
        AsmOperand *op = ops[i];
        char *c = op->constraint;
        if (isdigit((unsigned char)*c)) {
            int m = *c - '0';
            loc[i] = loc[m];
            loc[i].size = op->expr->ty->size > 8 ? 8 : op->expr->ty->size;
            continue;
        }
        if (loc[i].reg || loc[i].kind >= 2) continue;
        if (strchr(c, 'x') || strchr(c, 'v') || (is_flonum(op->expr->ty) && !strchr(c, 'r') && !is_mem_constraint(c))) {
            int k = 0;
            while (k < 16 && xmm_used[k]) k++;
            xmm_used[k] = true;
            loc[i].kind = 1;
            loc[i].xmm = k;
            continue;
        }
        char *r = NULL;
        for (size_t k = 0; k < sizeof(free_order) / sizeof(*free_order); k++)
            if (!used[REGIDX(free_order[k])]) {
                r = free_order[k];
                break;
            }
        if (!r) error_tok(node->tok, "inline asm: out of registers");
        used[REGIDX(r)] = true;
        loc[i].reg = r;
        loc[i].kind = is_mem_constraint(c) ? 4 : 0;
    }
    for (int k = 0; k < 14; k++) {
        bool callee_saved = !strcmp(gp_regs[k], "%rbx") || !strcmp(gp_regs[k], "%r12") ||
                            !strcmp(gp_regs[k], "%r13") || !strcmp(gp_regs[k], "%r14") || !strcmp(gp_regs[k], "%r15");
        if (callee_saved && used[k]) save[k] = true;
    }

    // evaluate operands into their frame slots
    for (int i = 0; i < n; i++) {
        AsmOperand *op = ops[i];
        bool is_out = i < as->nouts;
        if (is_out || loc[i].kind == 4) {
            gen_addr(op->expr);
            println("  mov %%rax, %d(%%rbp)", op->tmp->offset);
        }
        if (!is_out && loc[i].kind != 4 && loc[i].kind != 5) {
            gen_expr(op->expr);
            if (is_flonum(op->expr->ty)) println("  movsd %%xmm0, %d(%%rbp)", op->tmp->offset + 8);
            else println("  mov %%rax, %d(%%rbp)", op->tmp->offset + 8);
        }
        if (is_out && op->is_rw) {
            gen_addr(op->expr);
            load(op->expr->ty);
            if (is_flonum(op->expr->ty)) println("  movsd %%xmm0, %d(%%rbp)", op->tmp->offset + 8);
            else println("  mov %%rax, %d(%%rbp)", op->tmp->offset + 8);
        }
    }
    for (int k = 0; k < 14; k++)
        if (save[k]) println("  push %s", gp_regs[k]);

    // load registers: st(1) before st(0)
    int x87 = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++) {
            AsmOperand *op = ops[i];
            bool is_out = i < as->nouts;
            bool loads = !is_out || op->is_rw;
            if (!loads) continue;
            // an input matched to an output takes the output's place
            int off = op->tmp->offset;
            Type *ty = op->expr->ty;
            if ((loc[i].kind == 3 && pass == 0) || (loc[i].kind == 2 && pass == 1)) {
                if (ty->kind == TY_FLOAT) println("  flds %d(%%rbp)", off + 8);
                else if (is_flonum(ty)) println("  fldl %d(%%rbp)", off + 8);
                else println("  fildq %d(%%rbp)", off + 8);
                x87++;
            }
            if (pass == 1 && loc[i].kind == 0) println("  mov %d(%%rbp), %s", off + 8, loc[i].reg);
            if (pass == 1 && loc[i].kind == 1) {
                if (ty->kind == TY_FLOAT) println("  movss %d(%%rbp), %%xmm%d", off + 8, loc[i].xmm);
                else println("  movsd %d(%%rbp), %%xmm%d", off + 8, loc[i].xmm);
            }
        }
    for (int i = 0; i < n; i++)
        if (loc[i].kind == 4) println("  mov %d(%%rbp), %s", ops[i]->tmp->offset, loc[i].reg);

    // the template, with operands substituted
    static int asm_id;
    asm_id++;
    Str s = {0};
    for (char *p = as->templ; *p; p++) {
        if (*p != '%') {
            str_add(&s, p, 1);
            continue;
        }
        p++;
        if (*p == '%') {
            str_add(&s, "%", 1);
            continue;
        }
        if (*p == '=') {
            str_printf(&s, "%d", asm_id);
            continue;
        }
        char mod = 0;
        if (isalpha((unsigned char)*p)) mod = *p++;
        if (!isdigit((unsigned char)*p)) error_tok(node->tok, "inline asm: bad operand reference");
        int idx = (int)strtol(p, &p, 10);
        p--;
        if (idx >= n) error_tok(node->tok, "inline asm: operand %d out of range", idx);
        AsmLoc *l = &loc[idx];
        switch (l->kind) {
        case 0: {
            int sz = l->size;
            if (mod == 'b') sz = 1;
            else if (mod == 'w') sz = 2;
            else if (mod == 'k') sz = 4;
            else if (mod == 'q') sz = 8;
            if (sz != 1 && sz != 2 && sz != 4) sz = 8;
            str_puts(&s, sized_reg(l->reg, sz));
            break;
        }
        case 1: str_printf(&s, "%%xmm%d", l->xmm); break;
        case 2: str_puts(&s, "%st"); break;
        case 3: str_puts(&s, "%st(1)"); break;
        case 4: str_printf(&s, "(%s)", l->reg); break;
        case 5:
            if (mod == 'c' || mod == 'P') str_printf(&s, "%lld", (long long)l->imm);
            else str_printf(&s, "$%lld", (long long)l->imm);
            break;
        }
    }
    str_add(&s, "", 1);
    println("%s", s.buf);
    free(s.buf);

    // outputs to their slots, then to memory
    bool st1_clobbered = false;
    for (int i = 0; i < as->clobbers.len; i++)
        if (strstr(as->clobbers.data[i], "st(1)")) st1_clobbered = true;
    int out_t = 0;
    for (int i = 0; i < as->nouts; i++) {
        int off = ops[i]->tmp->offset;
        Type *ty = ops[i]->expr->ty;
        switch (loc[i].kind) {
        case 0: println("  mov %s, %d(%%rbp)", loc[i].reg, off + 8); break;
        case 1:
            if (ty->kind == TY_FLOAT) println("  movss %%xmm%d, %d(%%rbp)", loc[i].xmm, off + 8);
            else println("  movsd %%xmm%d, %d(%%rbp)", loc[i].xmm, off + 8);
            break;
        case 2:
            if (ty->kind == TY_FLOAT) println("  fstps %d(%%rbp)", off + 8);
            else if (is_flonum(ty)) println("  fstpl %d(%%rbp)", off + 8);
            else println("  fistpq %d(%%rbp)", off + 8);
            out_t = 1;
            break;
        }
    }
    for (int left = x87 - (st1_clobbered ? 1 : 0) - out_t; left > 0; left--) println("  fstp %%st(0)");
    for (int k = 13; k >= 0; k--)
        if (save[k]) println("  pop %s", gp_regs[k]);
    for (int i = 0; i < as->nouts; i++) {
        if (loc[i].kind == 4) continue; // written in place
        int off = ops[i]->tmp->offset;
        Type *ty = ops[i]->expr->ty;
        println("  mov %d(%%rbp), %%rdi", off);
        if (ty->kind == TY_FLOAT) {
            println("  movss %d(%%rbp), %%xmm0", off + 8);
            println("  movss %%xmm0, (%%rdi)");
        } else if (is_flonum(ty)) {
            println("  movsd %d(%%rbp), %%xmm0", off + 8);
            println("  movsd %%xmm0, (%%rdi)");
        } else {
            println("  mov %d(%%rbp), %%rax", off + 8);
            int sz = ty->size;
            println("  mov %s, (%%rdi)", sized_reg("%rax", sz == 1 || sz == 2 || sz == 4 ? sz : 8));
        }
    }
#undef REGIDX
}

// --- expressions ---

static void gen_expr(Node *node) {
    switch (node->kind) {
    case ND_NULL_EXPR:
        return;
    case ND_NUM: {
        if (node->ty->kind == TY_FLOAT) {
            union {
                float f32;
                uint32_t u32;
            } u = {(float)node->fval};
            println("  mov $%u, %%eax", u.u32);
            println("  movd %%eax, %%xmm0");
            return;
        }
        if (is_flonum(node->ty)) {
            union {
                double f64;
                uint64_t u64;
            } u = {node->fval};
            println("  movabs $%llu, %%rax", (unsigned long long)u.u64);
            println("  movq %%rax, %%xmm0");
            return;
        }
        int64_t v = node->val;
        if (node->ty->size <= 4 && node->ty->kind != TY_PTR) v = node->ty->is_unsigned ? (int64_t)(uint32_t)v : (int64_t)(int32_t)v;
        if (fits_i32(v)) println("  mov $%lld, %%rax", (long long)v);
        else if (v >= 0 && v <= 0xffffffffLL) println("  mov $%lld, %%eax", (long long)v);
        else println("  movabs $%lld, %%rax", (long long)v);
        return;
    }
    case ND_NEG:
        gen_expr(node->lhs);
        switch (node->ty->kind) {
        case TY_FLOAT:
            println("  mov $0x80000000, %%eax");
            println("  movd %%eax, %%xmm1");
            println("  xorps %%xmm1, %%xmm0");
            return;
        case TY_DOUBLE:
        case TY_LDOUBLE:
            println("  movabs $0x8000000000000000, %%rax");
            println("  movq %%rax, %%xmm1");
            println("  xorpd %%xmm1, %%xmm0");
            return;
        default:
            break;
        }
        if (node->ty->size == 8) println("  neg %%rax");
        else println("  neg %%eax");
        return;
    case ND_VAR:
        gen_addr(node);
        load(node->ty);
        return;
    case ND_MEMBER: {
        gen_addr(node);
        load(node->ty);
        Member *mem = node->member;
        if (mem->is_bitfield) {
            println("  shl $%d, %%rax", 64 - mem->bit_width - mem->bit_offset);
            if (mem->ty->is_unsigned) println("  shr $%d, %%rax", 64 - mem->bit_width);
            else println("  sar $%d, %%rax", 64 - mem->bit_width);
        }
        return;
    }
    case ND_DEREF:
        gen_expr(node->lhs);
        load(node->ty);
        return;
    case ND_ADDR:
        gen_addr(node->lhs);
        return;
    case ND_ASSIGN:
        if (node->lhs->kind == ND_VAR) {
            // the value first: nothing of ours is left on the stack across a call,
            // so `x = setjmp(...)` survives a longjmp
            Obj *var = node->lhs->var;
            gen_expr(node->rhs);
            if (var->ty->kind == TY_VLA) println("  mov %d(%%rbp), %%rdi", var->offset);
            else if (var->is_local) println("  lea %d(%%rbp), %%rdi", var->offset);
            else if (var->is_tls) {
                println("  mov %%fs:0, %%rdi");
                println("  add $%s@tpoff, %%rdi", var->asm_name);
            } else println("  lea %s(%%rip), %%rdi", var->asm_name);
            store_rdi(node->ty);
            return;
        }
        gen_addr(node->lhs);
        push();
        gen_expr(node->rhs);
        if (node->lhs->kind == ND_MEMBER && node->lhs->member->is_bitfield) {
            println("  mov %%rax, %%r8");
            Member *mem = node->lhs->member;
            println("  mov %%rax, %%rdi");
            println("  movabs $%lld, %%r9", (long long)((mem->bit_width >= 64 ? ~0ULL : (1ULL << mem->bit_width) - 1)));
            println("  and %%r9, %%rdi");
            println("  shl $%d, %%rdi", mem->bit_offset);
            println("  mov (%%rsp), %%rax");
            load(mem->ty);
            uint64_t mask = (mem->bit_width >= 64 ? ~0ULL : ((1ULL << mem->bit_width) - 1)) << mem->bit_offset;
            println("  movabs $%lld, %%r9", (long long)~mask);
            println("  and %%r9, %%rax");
            println("  or %%rdi, %%rax");
            store(node->ty);
            println("  mov %%r8, %%rax");
            // the value of the assignment is the stored, truncated value
            println("  shl $%d, %%rax", 64 - mem->bit_width);
            if (mem->ty->is_unsigned) println("  shr $%d, %%rax", 64 - mem->bit_width);
            else println("  sar $%d, %%rax", 64 - mem->bit_width);
            return;
        }
        store(node->ty);
        return;
    case ND_STMT_EXPR:
        for (Node *n = node->body; n; n = n->next) gen_stmt(n);
        return;
    case ND_COMMA:
        gen_expr(node->lhs);
        gen_expr(node->rhs);
        return;
    case ND_CAST:
        gen_expr(node->lhs);
        cast(node->lhs->ty, node->ty);
        return;
    case ND_MEMZERO:
        println("  lea %d(%%rbp), %%rdi", node->var->offset);
        println("  mov $%d, %%ecx", node->var->ty->size);
        println("  xor %%eax, %%eax");
        println("  rep stosb");
        return;
    case ND_COND: {
        int c = count();
        gen_expr(node->cond);
        cmp_zero(node->cond->ty);
        println("  je .L.else.%d", c);
        gen_expr(node->then);
        println("  jmp .L.end.%d", c);
        println(".L.else.%d:", c);
        gen_expr(node->els);
        println(".L.end.%d:", c);
        return;
    }
    case ND_NOT:
        gen_expr(node->lhs);
        cmp_zero(node->lhs->ty);
        println("  sete %%al");
        println("  movzbl %%al, %%eax");
        return;
    case ND_BITNOT:
        gen_expr(node->lhs);
        println("  not %%rax");
        return;
    case ND_LOGAND: {
        int c = count();
        gen_expr(node->lhs);
        cmp_zero(node->lhs->ty);
        println("  je .L.false.%d", c);
        gen_expr(node->rhs);
        cmp_zero(node->rhs->ty);
        println("  je .L.false.%d", c);
        println("  mov $1, %%eax");
        println("  jmp .L.end.%d", c);
        println(".L.false.%d:", c);
        println("  mov $0, %%eax");
        println(".L.end.%d:", c);
        return;
    }
    case ND_LOGOR: {
        int c = count();
        gen_expr(node->lhs);
        cmp_zero(node->lhs->ty);
        println("  jne .L.true.%d", c);
        gen_expr(node->rhs);
        cmp_zero(node->rhs->ty);
        println("  jne .L.true.%d", c);
        println("  mov $0, %%eax");
        println("  jmp .L.end.%d", c);
        println(".L.true.%d:", c);
        println("  mov $1, %%eax");
        println(".L.end.%d:", c);
        return;
    }
    case ND_FUNCALL: {
        int stack_args = push_args(node);
        bool direct = node->lhs->kind == ND_VAR && node->lhs->var->is_function && !node->lhs->var->is_local;
        if (!direct) {
            gen_expr(node->lhs);
            println("  mov %%rax, %%r10");
        }
        int gp = 0, fp = 0;
        if (node->ret_buffer && node->ty->size > 16) pop(argreg64[gp++]);
        for (Node *arg = node->args; arg; arg = arg->next) {
            Type *ty = arg->ty;
            if (arg->pass_by_stack) continue;
            switch (ty->kind) {
            case TY_STRUCT:
            case TY_UNION: {
                bool fp1 = has_flonum(ty, 0, 8, 0);
                bool fp2 = ty->size > 8 && has_flonum(ty, 8, 16, 0);
                // the struct was pushed as 1 or 2 eightbytes; pop the first, then the second
                if (fp1) popf(fp++);
                else pop(argreg64[gp++]);
                if (ty->size > 8) {
                    if (fp2) popf(fp++);
                    else pop(argreg64[gp++]);
                }
                break;
            }
            case TY_FLOAT:
            case TY_DOUBLE:
            case TY_LDOUBLE:
                popf(fp++);
                break;
            default:
                pop(argreg64[gp++]);
            }
        }
        println("  mov $%d, %%eax", fp);
        if (direct) println("  call %s", node->lhs->var->asm_name);
        else println("  call *%%r10");
        if (stack_args) println("  add $%d, %%rsp", stack_args * 8);
        depth -= stack_args;

        switch (node->ty->kind) {
        case TY_BOOL: println("  movzbl %%al, %%eax"); return;
        case TY_CHAR:
            println("  %s %%al, %%eax", node->ty->is_unsigned ? "movzbl" : "movsbl");
            return;
        case TY_SHORT:
            println("  %s %%ax, %%eax", node->ty->is_unsigned ? "movzwl" : "movswl");
            return;
        default:
            break;
        }
        if (node->ret_buffer && node->ty->size <= 16) {
            copy_ret_buffer(node->ret_buffer);
            println("  lea %d(%%rbp), %%rax", node->ret_buffer->offset);
        }
        return;
    }
    case ND_LABEL_VAL:
        println("  lea %s(%%rip), %%rax", node->unique_label);
        return;
    case ND_ALLOCA:
        gen_expr(node->lhs);
        println("  mov %%rax, %%rdi");
        builtin_alloca();
        return;
    case ND_BUILTIN:
        gen_builtin(node);
        return;
    case ND_TRAP:
        println("  ud2");
        return;
    case ND_VA_START: {
        int gp, fp, stack;
        param_regs(current_fn, &gp, &fp, &stack);
        gen_expr(node->lhs);
        println("  movl $%d, (%%rax)", gp * 8);
        println("  movl $%d, 4(%%rax)", 48 + fp * 16);
        println("  lea %d(%%rbp), %%rdx", 16 + stack);
        println("  mov %%rdx, 8(%%rax)");
        println("  lea %d(%%rbp), %%rdx", current_fn->va_area->offset);
        println("  mov %%rdx, 16(%%rax)");
        return;
    }
    case ND_VA_COPY:
        gen_expr(node->lhs);
        push();
        gen_expr(node->rhs);
        pop("%rdi");
        copy_bytes(24, "%rax", "%rdi");
        return;
    case ND_VA_ARG:
        gen_va_arg(node);
        return;
    case ND_CLEANUP_EXPR:
        gen_expr(node->lhs);
        if (is_flonum(node->ty)) pushf();
        else push();
        gen_expr(node->cleanup);
        if (is_flonum(node->ty)) popf(0);
        else pop("%rax");
        return;
    default:
        break;
    }

    // binary operators
    if (is_flonum(node->lhs->ty)) {
        gen_expr(node->rhs);
        pushf();
        gen_expr(node->lhs);
        popf(1);
        char *sz = node->lhs->ty->kind == TY_FLOAT ? "ss" : "sd";
        switch (node->kind) {
        case ND_ADD: println("  add%s %%xmm1, %%xmm0", sz); return;
        case ND_SUB: println("  sub%s %%xmm1, %%xmm0", sz); return;
        case ND_MUL: println("  mul%s %%xmm1, %%xmm0", sz); return;
        case ND_DIV: println("  div%s %%xmm1, %%xmm0", sz); return;
        case ND_EQ:
        case ND_NE:
        case ND_LT:
        case ND_LE:
            println("  ucomi%s %%xmm0, %%xmm1", sz);
            if (node->kind == ND_EQ) {
                println("  sete %%al");
                println("  setnp %%dl");
                println("  and %%dl, %%al");
            } else if (node->kind == ND_NE) {
                println("  setne %%al");
                println("  setp %%dl");
                println("  or %%dl, %%al");
            } else if (node->kind == ND_LT) {
                println("  seta %%al");
            } else {
                println("  setae %%al");
            }
            println("  and $1, %%al");
            println("  movzbl %%al, %%eax");
            return;
        default:
            error_tok(node->tok, "invalid expression");
        }
    }

    gen_expr(node->rhs);
    push();
    gen_expr(node->lhs);
    pop("%rdi");

    char *ax, *di, *dx;
    if (node->lhs->ty->kind == TY_LONG || node->lhs->ty->base || node->lhs->ty->size == 8) {
        ax = "%rax";
        di = "%rdi";
        dx = "%rdx";
    } else {
        ax = "%eax";
        di = "%edi";
        dx = "%edx";
    }

    switch (node->kind) {
    case ND_ADD: println("  add %s, %s", di, ax); return;
    case ND_SUB: println("  sub %s, %s", di, ax); return;
    case ND_MUL: println("  imul %s, %s", di, ax); return;
    case ND_DIV:
    case ND_MOD:
        if (node->ty->is_unsigned) {
            println("  mov $0, %s", dx);
            println("  div %s", di);
        } else {
            if (node->lhs->ty->size == 8) println("  cqo");
            else println("  cltd");
            println("  idiv %s", di);
        }
        if (node->kind == ND_MOD) println("  mov %%rdx, %%rax");
        return;
    case ND_BITAND: println("  and %s, %s", di, ax); return;
    case ND_BITOR: println("  or %s, %s", di, ax); return;
    case ND_BITXOR: println("  xor %s, %s", di, ax); return;
    case ND_EQ:
    case ND_NE:
    case ND_LT:
    case ND_LE:
        println("  cmp %s, %s", di, ax);
        if (node->kind == ND_EQ) println("  sete %%al");
        else if (node->kind == ND_NE) println("  setne %%al");
        else if (node->kind == ND_LT) println("  %s %%al", node->lhs->ty->is_unsigned ? "setb" : "setl");
        else println("  %s %%al", node->lhs->ty->is_unsigned ? "setbe" : "setle");
        println("  movzbl %%al, %%eax");
        return;
    case ND_SHL:
        println("  mov %%rdi, %%rcx");
        println("  shl %%cl, %s", ax);
        return;
    case ND_SHR:
        println("  mov %%rdi, %%rcx");
        if (node->lhs->ty->is_unsigned) println("  shr %%cl, %s", ax);
        else println("  sar %%cl, %s", ax);
        return;
    default:
        break;
    }
    error_tok(node->tok, "invalid expression");
}

// --- statements ---

static void gen_stmt(Node *node) {
    switch (node->kind) {
    case ND_IF: {
        int c = count();
        gen_expr(node->cond);
        cmp_zero(node->cond->ty);
        println("  je .L.else.%d", c);
        gen_stmt(node->then);
        println("  jmp .L.end.%d", c);
        println(".L.else.%d:", c);
        if (node->els) gen_stmt(node->els);
        println(".L.end.%d:", c);
        return;
    }
    case ND_FOR: {
        int c = count();
        if (node->init) gen_stmt(node->init);
        println(".L.begin.%d:", c);
        if (node->cond) {
            gen_expr(node->cond);
            cmp_zero(node->cond->ty);
            println("  je %s", node->brk_label);
        }
        gen_stmt(node->then);
        println("%s:", node->cont_label);
        if (node->inc) gen_expr(node->inc);
        println("  jmp .L.begin.%d", c);
        println("%s:", node->brk_label);
        return;
    }
    case ND_DO: {
        int c = count();
        println(".L.begin.%d:", c);
        gen_stmt(node->then);
        println("%s:", node->cont_label);
        gen_expr(node->cond);
        cmp_zero(node->cond->ty);
        println("  jne .L.begin.%d", c);
        println("%s:", node->brk_label);
        return;
    }
    case ND_SWITCH: {
        gen_expr(node->cond);
        bool wide = node->cond->ty->size == 8;
        char *ax = wide ? "%rax" : "%eax";
        char *di = wide ? "%rdi" : "%edi";
        for (Node *n = node->case_next; n; n = n->case_next) {
            int64_t b = wide ? n->begin : (int32_t)n->begin;
            int64_t e = wide ? n->end : (int32_t)n->end;
            if (n->begin == n->end) {
                if (fits_i32(b)) println("  cmp $%lld, %s", (long long)b, ax);
                else {
                    println("  movabs $%lld, %%rdx", (long long)b);
                    println("  cmp %%rdx, %%rax");
                }
                println("  je %s", n->label);
                continue;
            }
            // GNU case ranges
            println("  mov %s, %s", ax, di);
            if (fits_i32(b)) println("  sub $%lld, %s", (long long)b, di);
            else {
                println("  movabs $%lld, %%rdx", (long long)b);
                println("  sub %%rdx, %%rdi");
            }
            int64_t span = (int64_t)((uint64_t)e - (uint64_t)b);
            if (wide ? fits_i32(span) : (span >= 0 && span <= 0x7fffffff)) println("  cmp $%lld, %s", (long long)span, di);
            else {
                println("  movabs $%lld, %%rdx", (long long)span);
                println("  cmp %%rdx, %%rdi");
            }
            println("  jbe %s", n->label);
        }
        if (node->default_case) println("  jmp %s", node->default_case->label);
        println("  jmp %s", node->brk_label);
        gen_stmt(node->then);
        println("%s:", node->brk_label);
        return;
    }
    case ND_CASE:
        println("%s:", node->label);
        gen_stmt(node->lhs);
        return;
    case ND_BLOCK:
        for (Node *n = node->body; n; n = n->next) gen_stmt(n);
        return;
    case ND_GOTO:
        println("  jmp %s", node->unique_label);
        return;
    case ND_GOTO_EXPR:
        gen_expr(node->lhs);
        println("  jmp *%%rax");
        return;
    case ND_LABEL:
        println("%s:", node->unique_label);
        gen_stmt(node->lhs);
        return;
    case ND_RETURN:
        if (node->lhs) {
            gen_expr(node->lhs);
            Type *ty = node->lhs->ty;
            if (ty->kind == TY_STRUCT || ty->kind == TY_UNION) {
                if (ty->size <= 16) copy_struct_reg();
                else copy_struct_mem();
            }
        }
        println("  jmp %s", return_label);
        return;
    case ND_EXPR_STMT:
        gen_expr(node->lhs);
        return;
    case ND_ASM:
        gen_asm(node);
        return;
    default:
        break;
    }
    // expressions used as statements (from C++ lowering)
    gen_expr(node);
}

// --- frames ---

static void assign_lvar_offsets(Obj *prog) {
    for (Obj *fn = prog; fn; fn = fn->next) {
        if (!fn->is_function || !fn->is_definition || fn->alias_of) continue;
        int top = 16;
        int bottom = 0;
        int gp = 0, fp = 0;

        // parameters passed on the stack sit above the return address
        for (Obj *var = fn->params; var; var = var->next) {
            Type *ty = var->ty;
            switch (ty->kind) {
            case TY_STRUCT:
            case TY_UNION:
                if (ty->size <= 16) {
                    bool fp1 = has_flonum(ty, 0, 8, 0);
                    bool fp2 = ty->size > 8 && has_flonum(ty, 8, 16, 0);
                    int nfp = fp1 + (ty->size > 8 ? fp2 : 0);
                    int ngp = !fp1 + (ty->size > 8 ? !fp2 : 0);
                    if (fp + nfp <= FP_MAX && gp + ngp <= GP_MAX) {
                        fp += nfp;
                        gp += ngp;
                        continue;
                    }
                }
                break;
            case TY_FLOAT:
            case TY_DOUBLE:
            case TY_LDOUBLE:
                if (fp++ < FP_MAX) continue;
                break;
            default:
                if (gp++ < GP_MAX) continue;
            }
            top = align_to(top, 8);
            var->offset = top;
            top += align_to(var->ty->size, 8);
        }

        for (Obj *var = fn->locals; var; var = var->next) {
            if (var->offset) continue;
            int align = (var->ty->kind == TY_ARRAY && var->ty->size >= 16) ? MAX(16, var->align) : var->align;
            if (align < 1) align = 1;
            bottom += var->ty->size > 0 ? var->ty->size : 0;
            bottom = align_to(bottom, align);
            var->offset = -bottom;
        }
        fn->stack_size = align_to(bottom, 16);
    }
}

static void store_fp(int r, int offset, int sz) {
    if (sz == 4) println("  movss %%xmm%d, %d(%%rbp)", r, offset);
    else println("  movsd %%xmm%d, %d(%%rbp)", r, offset);
}

static void store_gp(int r, int offset, int sz) {
    switch (sz) {
    case 1: println("  mov %s, %d(%%rbp)", argreg8[r], offset); return;
    case 2: println("  mov %s, %d(%%rbp)", argreg16[r], offset); return;
    case 4: println("  mov %s, %d(%%rbp)", argreg32[r], offset); return;
    case 8: println("  mov %s, %d(%%rbp)", argreg64[r], offset); return;
    default:
        for (int i = 0; i < sz; i++) {
            println("  mov %s, %d(%%rbp)", argreg8[r], offset + i);
            println("  shr $8, %s", argreg64[r]);
        }
        return;
    }
}

static void emit_symbol_header(Obj *var, bool is_func) {
    if (var->is_weak || (var->is_inline && !var->is_static && is_func)) println("  .weak %s", var->asm_name);
    else if (!var->is_static) println("  .globl %s", var->asm_name);
    else println("  .local %s", var->asm_name);
}

static void emit_data(Obj *prog) {
    for (Obj *var = prog; var; var = var->next) {
        if (var->is_function || !var->is_definition) continue;

        if (var->alias_of) {
            emit_symbol_header(var, false);
            println("  .set %s, %s", var->asm_name, var->alias_of);
            continue;
        }
        int align = (var->ty->kind == TY_ARRAY && var->ty->size >= 16) ? MAX(16, var->align) : var->align;
        if (align < 1) align = 1;
        int size = var->ty->size > 0 ? var->ty->size : 0;

        if (var->is_common) {
            println("  .comm %s, %d, %d", var->asm_name, size ? size : 1, align);
            continue;
        }
        if (!(var->is_static && var->asm_name[0] == '.')) emit_symbol_header(var, false);

        if (var->is_tls) {
            if (var->init_data) println("  .section .tdata,\"awT\",@progbits");
            else println("  .section .tbss,\"awT\",@nobits");
        } else if (var->init_data) {
            if (var->is_rodata) println("  .section .rodata");
            else println("  .data");
        } else {
            println("  .bss");
        }
        println("  .type %s, @object", var->asm_name);
        println("  .size %s, %d", var->asm_name, size);
        println("  .p2align %d", __builtin_ctz(align));
        println("%s:", var->asm_name);

        if (!var->init_data) {
            println("  .zero %d", size ? size : 1);
            continue;
        }
        Relocation *rel = var->rel;
        int pos = 0;
        while (pos < size) {
            if (rel && rel->offset == pos) {
                if (rel->addend) println("  .quad %s%+ld", *rel->label, rel->addend);
                else println("  .quad %s", *rel->label);
                rel = rel->next;
                pos += 8;
                continue;
            }
            // a run of bytes up to the next relocation
            int end = rel ? rel->offset : size;
            while (pos < end) {
                int n = MIN(16, end - pos);
                Str line = {0};
                str_puts(&line, "  .byte ");
                for (int i = 0; i < n; i++) str_printf(&line, i ? ",%d" : "%d", (unsigned char)var->init_data[pos + i]);
                str_add(&line, "", 1);
                println("%s", line.buf);
                free(line.buf);
                pos += n;
            }
        }
    }
}

static void emit_text(Obj *prog) {
    for (Obj *fn = prog; fn; fn = fn->next) {
        if (!fn->is_function || !fn->is_definition) continue;
        if (fn->alias_of) {
            emit_symbol_header(fn, true);
            println("  .set %s, %s", fn->asm_name, fn->alias_of);
            continue;
        }
        if (!fn->is_live) continue;

        emit_symbol_header(fn, true);
        println("  .text");
        println("  .type %s, @function", fn->asm_name);
        println("%s:", fn->asm_name);
        current_fn = fn;
        return_label = format(".L.return.%d", count());

        println("  push %%rbp");
        println("  mov %%rsp, %%rbp");
        if (fn->stack_size) println("  sub $%d, %%rsp", fn->stack_size);
        println("  mov %%rsp, %d(%%rbp)", fn->alloca_bottom->offset);

        if (fn->va_area) {
            int off = fn->va_area->offset;
            for (int i = 0; i < GP_MAX; i++) println("  mov %s, %d(%%rbp)", argreg64[i], off + i * 8);
            println("  test %%al, %%al");
            int c = count();
            println("  je .L.novec.%d", c);
            for (int i = 0; i < FP_MAX; i++) println("  movsd %%xmm%d, %d(%%rbp)", i, off + 48 + i * 16);
            println(".L.novec.%d:", c);
        }

        // spill register parameters
        int gp = 0, fp = 0;
        for (Obj *var = fn->params; var; var = var->next) {
            if (var->offset > 0) continue;
            Type *ty = var->ty;
            switch (ty->kind) {
            case TY_STRUCT:
            case TY_UNION:
                if (has_flonum(ty, 0, 8, 0)) store_fp(fp++, var->offset, MIN(8, ty->size));
                else store_gp(gp++, var->offset, MIN(8, ty->size));
                if (ty->size > 8) {
                    if (has_flonum(ty, 8, 16, 0)) store_fp(fp++, var->offset + 8, ty->size - 8);
                    else store_gp(gp++, var->offset + 8, ty->size - 8);
                }
                break;
            case TY_FLOAT:
            case TY_DOUBLE:
            case TY_LDOUBLE:
                store_fp(fp++, var->offset, ty->size);
                break;
            default:
                store_gp(gp++, var->offset, ty->size);
            }
        }

        depth = 0;
        gen_stmt(fn->body);
        if (depth != 0) error("internal error: stack depth %d in %s", depth, fn->name);

        // [C11 5.1.2.2.3] reaching the end of main returns 0
        if (!strcmp(fn->name, "main")) println("  mov $0, %%eax");
        println("%s:", return_label);
        println("  mov %%rbp, %%rsp");
        println("  pop %%rbp");
        println("  ret");
        println("  .size %s, .-%s", fn->asm_name, fn->asm_name);

        if (fn->is_ctor_attr) {
            println("  .section .init_array,\"aw\"");
            println("  .p2align 3");
            println("  .quad %s", fn->asm_name);
            println("  .text");
        }
    }
}

void codegen(Obj *prog, Str *o) {
    out = o;
    if (base_file) println("  .file \"%s\"", base_file);
    assign_lvar_offsets(prog);
    for (int i = 0; i < toplevel_asm.len; i++) println("%s", toplevel_asm.data[i]);
    emit_data(prog);
    emit_text(prog);
    println("  .section .note.GNU-stack,\"\",@progbits");
}
