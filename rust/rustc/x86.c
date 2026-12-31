// The x86-64 backend: IR to machine code, one instruction at a time. Every
// IR operand lives in memory, so each instruction loads into rax/rcx (or
// xmm0/xmm1), operates and stores. Pointer operands go through r11 (r10
// for a second one). Calls to other functions, data and C symbols are left
// as fixups for emit.c.
#include <stdlib.h>
#include <string.h>
#include "rustc.h"

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11 };

static MCode *M;
static IRFunc *F;

static void b1(int x) {
    if (M->len + 16 > M->cap) {
        M->cap = M->cap ? M->cap * 2 : 65536;
        M->code = xrealloc(M->code, M->cap);
    }
    M->code[M->len++] = (uint8_t)x;
}
static void b4(int32_t x) {
    for (int i = 0; i < 4; i++) b1((x >> (8 * i)) & 0xff);
}
static void b8(int64_t x) {
    for (int i = 0; i < 8; i++) b1((x >> (8 * i)) & 0xff);
}

static void fixup(int kind, int target, const char *sym) {
    if (M->nfix == M->capfix) {
        M->capfix = M->capfix ? M->capfix * 2 : 1024;
        M->fix = xrealloc(M->fix, M->capfix * sizeof(Fixup));
    }
    M->fix[M->nfix++] = (Fixup){M->len, kind, target, sym};
    b4(0);
}

// [base + disp] with reg in ModRM.reg; prefix/rex.w/opcode bytes before
static void op_mem(int pfx, bool w, const uint8_t *opc, int nopc, int reg, int base, int32_t disp, bool byte_reg) {
    if (pfx) b1(pfx);
    int rex = 0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | ((base & 8) ? 1 : 0);
    if (rex != 0x40 || (byte_reg && reg >= 4)) b1(rex);
    // mandatory prefixes for SSE come before REX: handled by pfx
    for (int i = 0; i < nopc; i++) b1(opc[i]);
    b1(0x80 | ((reg & 7) << 3) | (base & 7));
    if ((base & 7) == 4) b1(0x24);
    b4(disp);
}

static void op_rr(int pfx, bool w, const uint8_t *opc, int nopc, int reg, int rm) {
    if (pfx) b1(pfx);
    int rex = 0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | ((rm & 8) ? 1 : 0);
    if (rex != 0x40) b1(rex);
    for (int i = 0; i < nopc; i++) b1(opc[i]);
    b1(0xC0 | ((reg & 7) << 3) | (rm & 7));
}

#define OPC(...) ((const uint8_t[]){__VA_ARGS__}), sizeof((const uint8_t[]){__VA_ARGS__})

typedef struct Mem {
    int base;
    int32_t disp;
} Mem;

static int64_t slot_disp(int slot) {
    Slot *s = &F->slots[slot];
    if (s->param_off >= 0) return 16 + s->param_off;
    return s->frame_off;
}

static void mov_r_m64(int reg, Mem m) { op_mem(0, true, OPC(0x8B), reg, m.base, m.disp, false); }

// where an operand is; DEREF loads its pointer into `scratch`
static Mem addr(Opnd o, int scratch) {
    switch (o.kind) {
    case OP_SLOT: return (Mem){RBP, (int32_t)(slot_disp(o.slot) + o.off)};
    case OP_DEREF:
        mov_r_m64(scratch, (Mem){RBP, (int32_t)(slot_disp(o.slot) + o.ptr_off)});
        return (Mem){scratch, (int32_t)o.off};
    case OP_STATIC:
        // lea scratch, [rip + static]
        op_rr(0, true, OPC(0x8D), scratch, 5);  // placeholder ModRM; fix below
        M->len--;                              // drop the ModRM we just wrote
        b1(0x05 | ((scratch & 7) << 3));
        fixup(3, o.slot, NULL);
        return (Mem){scratch, (int32_t)o.off};
    }
    fatal("internal error: bad operand %d", o.kind);
}

// load size bytes into a 64-bit register, extending
static void load(int reg, Mem m, int size, bool sign) {
    switch (size) {
    case 1: op_mem(0, true, OPC(0x0F, sign ? 0xBE : 0xB6), reg, m.base, m.disp, false); break;
    case 2: op_mem(0, true, OPC(0x0F, sign ? 0xBF : 0xB7), reg, m.base, m.disp, false); break;
    case 4:
        if (sign) op_mem(0, true, OPC(0x63), reg, m.base, m.disp, false);
        else op_mem(0, false, OPC(0x8B), reg, m.base, m.disp, false);
        break;
    default: op_mem(0, true, OPC(0x8B), reg, m.base, m.disp, false); break;
    }
}

static void store(Mem m, int reg, int size) {
    switch (size) {
    case 1: op_mem(0, false, OPC(0x88), reg, m.base, m.disp, true); break;
    case 2: op_mem(0x66, false, OPC(0x89), reg, m.base, m.disp, false); break;
    case 4: op_mem(0, false, OPC(0x89), reg, m.base, m.disp, false); break;
    case 8: op_mem(0, true, OPC(0x89), reg, m.base, m.disp, false); break;
    default: fatal("internal error: store size %d", size);
    }
}

static void mov_imm(int reg, int64_t v) {
    if (v >= 0 && v <= 0xffffffffLL) {
        // mov r32, imm32 (zero-extends)
        if (reg & 8) b1(0x41);
        b1(0xB8 + (reg & 7));
        b4((int32_t)v);
        return;
    }
    b1(0x48 | ((reg & 8) ? 1 : 0));
    b1(0xB8 + (reg & 7));
    b8(v);
}

static void lea_r(int reg, Mem m) { op_mem(0, true, OPC(0x8D), reg, m.base, m.disp, false); }

// load an operand (memory or immediate) into reg
static void load_op(int reg, Opnd o, int size, bool sign, int scratch) {
    if (o.kind == OP_IMM) {
        int64_t v = o.imm;
        if (size < 8) {
            int64_t mask = (1LL << (size * 8)) - 1;
            v &= mask;
            if (sign && (v >> (size * 8 - 1)) & 1) v |= ~mask;
        }
        mov_imm(reg, v);
        return;
    }
    load(reg, addr(o, scratch), size, sign);
}

// copy n bytes between memory operands (through rax)
static void copy_mem(Mem d, Mem s, int64_t n) {
    if (n > 128) {
        lea_r(RSI, s);
        lea_r(RDI, d);
        mov_imm(RCX, n);
        b1(0xF3);
        b1(0xA4);  // rep movsb
        return;
    }
    int64_t k = 0;
    while (n - k >= 8) {
        load(RAX, (Mem){s.base, s.disp + (int32_t)k}, 8, false);
        store((Mem){d.base, d.disp + (int32_t)k}, RAX, 8);
        k += 8;
    }
    if (n - k >= 4) {
        load(RAX, (Mem){s.base, s.disp + (int32_t)k}, 4, false);
        store((Mem){d.base, d.disp + (int32_t)k}, RAX, 4);
        k += 4;
    }
    if (n - k >= 2) {
        load(RAX, (Mem){s.base, s.disp + (int32_t)k}, 2, false);
        store((Mem){d.base, d.disp + (int32_t)k}, RAX, 2);
        k += 2;
    }
    if (n - k >= 1) {
        load(RAX, (Mem){s.base, s.disp + (int32_t)k}, 1, false);
        store((Mem){d.base, d.disp + (int32_t)k}, RAX, 1);
    }
}

static void zero_mem(Mem d, int64_t n) {
    if (n > 128) {
        lea_r(RDI, d);
        mov_imm(RCX, n);
        op_rr(0, false, OPC(0x31), RAX, RAX);
        b1(0xF3);
        b1(0xAA);  // rep stosb
        return;
    }
    op_rr(0, false, OPC(0x31), RAX, RAX);
    int64_t k = 0;
    while (n - k >= 8) store((Mem){d.base, d.disp + (int32_t)k}, RAX, 8), k += 8;
    if (n - k >= 4) store((Mem){d.base, d.disp + (int32_t)k}, RAX, 4), k += 4;
    if (n - k >= 2) store((Mem){d.base, d.disp + (int32_t)k}, RAX, 2), k += 2;
    if (n - k >= 1) store((Mem){d.base, d.disp + (int32_t)k}, RAX, 1);
}

// store an immediate of any size up to 8
static void store_imm(Mem d, int64_t v, int size) {
    mov_imm(RAX, v);
    store(d, RAX, size);
}

// SSE
static void sse_load(int xmm, Mem m, int size) {
    // movsd/movss xmm, [m]
    op_mem(size == 4 ? 0xF3 : 0xF2, false, OPC(0x0F, 0x10), xmm, m.base, m.disp, false);
}
static void sse_store(Mem m, int xmm, int size) { op_mem(size == 4 ? 0xF3 : 0xF2, false, OPC(0x0F, 0x11), xmm, m.base, m.disp, false); }
static void sse_rr(int size, int op, int x, int y) { op_rr(size == 4 ? 0xF3 : 0xF2, false, (const uint8_t[]){0x0F, (uint8_t)op}, 2, x, y); }
static void ucomi(int size, int x, int y) {
    if (size == 4) op_rr(0, false, OPC(0x0F, 0x2E), x, y);
    else op_rr(0x66, false, OPC(0x0F, 0x2E), x, y);
}
static void setcc(int cc, int reg) { op_rr(0, false, (const uint8_t[]){0x0F, (uint8_t)(0x90 | cc)}, 2, 0, reg); }

enum { CC_O, CC_NO, CC_B, CC_AE, CC_E, CC_NE, CC_BE, CC_A, CC_S, CC_NS, CC_P, CC_NP, CC_L, CC_GE, CC_LE, CC_G };

static void load_float(int xmm, Opnd o, int size, int scratch) {
    if (o.kind == OP_IMM) {
        mov_imm(RAX, o.imm);
        // movq xmm, rax
        if (size == 4) op_rr(0x66, false, OPC(0x0F, 0x6E), xmm, RAX);
        else op_rr(0x66, true, OPC(0x0F, 0x6E), xmm, RAX);
        return;
    }
    sse_load(xmm, addr(o, scratch), size);
}

// ---------- labels ----------
static int *label_pos;
typedef struct LFix {
    int at, label;
} LFix;
static LFix *lfix;
static int nlfix, caplfix;

static void jump_to(int label) {
    if (nlfix == caplfix) {
        caplfix = caplfix ? caplfix * 2 : 256;
        lfix = xrealloc(lfix, caplfix * sizeof(LFix));
    }
    lfix[nlfix++] = (LFix){M->len, label};
    b4(0);
}

static void call_sym(const char *sym) {
    b1(0xE8);
    fixup(2, 0, sym);
}

static void gen_bin(Ins *i) {
    int size = i->size;
    bool sign = i->flags & IRF_SIGNED;
    if (i->flags & IRF_FLOAT) {
        load_float(0, i->a, size, R11);
        load_float(1, i->b, size, R10);
        Mem d;
        switch (i->bop) {
        case BIN_ADD: sse_rr(size, 0x58, 0, 1); break;
        case BIN_SUB: sse_rr(size, 0x5C, 0, 1); break;
        case BIN_MUL: sse_rr(size, 0x59, 0, 1); break;
        case BIN_DIV: sse_rr(size, 0x5E, 0, 1); break;
        case BIN_REM:
            if (size == 4) {
                sse_rr(4, 0x5A, 0, 0);  // cvtss2sd
                sse_rr(4, 0x5A, 1, 1);
                call_sym("fmod");
                sse_rr(8, 0x5A, 0, 0);  // cvtsd2ss
            } else call_sym("fmod");
            break;
        default: {
            // comparisons
            int cc;
            switch (i->bop) {
            case BIN_EQ:
            case BIN_NE:
                ucomi(size, 0, 1);
                if (i->bop == BIN_EQ) {
                    setcc(CC_E, RAX);
                    setcc(CC_NP, RCX);
                    op_rr(0, false, OPC(0x20), RCX, RAX);  // and al, cl
                } else {
                    setcc(CC_NE, RAX);
                    setcc(CC_P, RCX);
                    op_rr(0, false, OPC(0x08), RCX, RAX);  // or al, cl
                }
                goto stb;
            case BIN_LT: ucomi(size, 1, 0); cc = CC_A; break;
            case BIN_LE: ucomi(size, 1, 0); cc = CC_AE; break;
            case BIN_GT: ucomi(size, 0, 1); cc = CC_A; break;
            default: ucomi(size, 0, 1); cc = CC_AE; break;
            }
            setcc(cc, RAX);
        stb:
            d = addr(i->dst, R11);
            store(d, RAX, 1);
            return;
        }
        }
        d = addr(i->dst, R11);
        sse_store(d, 0, size);
        return;
    }
    load_op(RAX, i->a, size, sign, R11);
    load_op(RCX, i->b, size, sign, R10);
    switch (i->bop) {
    case BIN_ADD: op_rr(0, true, OPC(0x01), RCX, RAX); break;
    case BIN_SUB: op_rr(0, true, OPC(0x29), RCX, RAX); break;
    case BIN_MUL: op_rr(0, true, OPC(0x0F, 0xAF), RAX, RCX); break;
    case BIN_DIV:
    case BIN_REM:
        if (sign) {
            b1(0x48);
            b1(0x99);  // cqo
            op_rr(0, true, OPC(0xF7), 7, RCX);  // idiv rcx
        } else {
            op_rr(0, false, OPC(0x31), RDX, RDX);
            op_rr(0, true, OPC(0xF7), 6, RCX);  // div rcx
        }
        if (i->bop == BIN_REM) op_rr(0, true, OPC(0x89), RDX, RAX);
        break;
    case BIN_AND: op_rr(0, true, OPC(0x21), RCX, RAX); break;
    case BIN_OR: op_rr(0, true, OPC(0x09), RCX, RAX); break;
    case BIN_XOR: op_rr(0, true, OPC(0x31), RCX, RAX); break;
    case BIN_SHL:
    case BIN_SHR:
        // mask the amount like a release build: and ecx, bits-1
        op_rr(0, false, OPC(0x83), 4, RCX);
        b1(size * 8 - 1);
        op_rr(0, true, OPC(0xD3), i->bop == BIN_SHL ? 4 : sign ? 7 : 5, RAX);
        break;
    default: {
        op_rr(0, true, OPC(0x39), RCX, RAX);  // cmp rax, rcx
        int cc;
        switch (i->bop) {
        case BIN_EQ: cc = CC_E; break;
        case BIN_NE: cc = CC_NE; break;
        case BIN_LT: cc = sign ? CC_L : CC_B; break;
        case BIN_LE: cc = sign ? CC_LE : CC_BE; break;
        case BIN_GT: cc = sign ? CC_G : CC_A; break;
        default: cc = sign ? CC_GE : CC_AE; break;
        }
        setcc(cc, RAX);
        store(addr(i->dst, R11), RAX, 1);
        return;
    }
    }
    store(addr(i->dst, R11), RAX, size);
}

static void gen_cast(Ins *i) {
    int fs = i->size, ts = i->size2;
    bool ff = i->flags & IRF_FLOAT, tf = i->flags2 & IRF_FLOAT;
    bool fsg = i->flags & IRF_SIGNED, tsg = i->flags2 & IRF_SIGNED;
    if (!ff && !tf) {
        load_op(RAX, i->a, fs, fsg, R11);
        store(addr(i->dst, R11), RAX, ts);
        return;
    }
    if (!ff && tf) {
        load_op(RAX, i->a, fs, fsg, R11);
        if (!fsg && fs == 8) {
            // u64 -> float: halve when the top bit is set
            // test rax, rax; js big
            op_rr(0, true, OPC(0x85), RAX, RAX);
            b1(0x78);
            int at = M->len;
            b1(0);
            op_rr(ts == 4 ? 0xF3 : 0xF2, true, OPC(0x0F, 0x2A), 0, RAX);
            b1(0xEB);
            int at2 = M->len;
            b1(0);
            M->code[at] = M->len - at - 1;
            // big: rcx = rax; shr rax,1; and ecx,1; or rax,rcx; cvt; add x0,x0
            op_rr(0, true, OPC(0x89), RAX, RCX);
            op_rr(0, true, OPC(0xD1), 5, RAX);
            op_rr(0, false, OPC(0x83), 4, RCX);
            b1(1);
            op_rr(0, true, OPC(0x09), RCX, RAX);
            op_rr(ts == 4 ? 0xF3 : 0xF2, true, OPC(0x0F, 0x2A), 0, RAX);
            sse_rr(ts, 0x58, 0, 0);
            M->code[at2] = M->len - at2 - 1;
        } else op_rr(ts == 4 ? 0xF3 : 0xF2, true, OPC(0x0F, 0x2A), 0, RAX);  // cvtsi2sd xmm0, rax
        sse_store(addr(i->dst, R11), 0, ts);
        return;
    }
    if (ff && !tf) {
        load_float(0, i->a, fs, R11);
        // NaN -> 0
        // cvttsd2si rax, xmm0 (64-bit), then clamp to the target range
        if (!tsg && ts == 8) {
            // u64: values >= 2^63 need subtracting first; keep simple: through i64 for the low range
            op_rr(fs == 4 ? 0xF3 : 0xF2, true, OPC(0x0F, 0x2C), RAX, 0);
        } else op_rr(fs == 4 ? 0xF3 : 0xF2, true, OPC(0x0F, 0x2C), RAX, 0);
        if (ts < 8 || !tsg) {
            int64_t lo, hi;
            if (tsg) {
                lo = -(1LL << (ts * 8 - 1));
                hi = (1LL << (ts * 8 - 1)) - 1;
            } else {
                lo = 0;
                hi = ts == 8 ? INT64_MAX : (int64_t)((1ULL << (ts * 8)) - 1);
            }
            // if (rax < lo) rax = lo; if (rax > hi) rax = hi   (signed compares)
            mov_imm(RCX, lo);
            op_rr(0, true, OPC(0x39), RCX, RAX);
            op_rr(0, true, OPC(0x0F, 0x4C), RAX, RCX);  // cmovl rax, rcx
            mov_imm(RCX, hi);
            op_rr(0, true, OPC(0x39), RCX, RAX);
            op_rr(0, true, OPC(0x0F, 0x4F), RAX, RCX);  // cmovg rax, rcx
        }
        // NaN: ucomisd xmm0, xmm0; jp -> 0
        ucomi(fs, 0, 0);
        op_rr(0, false, OPC(0x31), RCX, RCX);
        op_rr(0, true, OPC(0x0F, 0x4A), RAX, RCX);  // cmovp rax, rcx
        store(addr(i->dst, R11), RAX, ts);
        return;
    }
    // float -> float
    load_float(0, i->a, fs, R11);
    if (fs != ts) sse_rr(fs, 0x5A, 0, 0);
    sse_store(addr(i->dst, R11), 0, ts);
}

static int arg_area(Ins *i) {
    int64_t a = 0;
    for (int k = 0; k < i->nargs; k++) a += (i->args[k].size + 7) / 8 * 8;
    return (int)((a + 15) / 16 * 16);
}

static void push_args(Ins *i, int area) {
    if (area) {
        op_rr(0, true, OPC(0x81), 5, RSP);  // sub rsp, imm32
        b4(area);
    }
    int64_t off = 0;
    for (int k = 0; k < i->nargs; k++) {
        IRArg *a = &i->args[k];
        if (a->size > 0) {
            if (a->o.kind == OP_IMM) store_imm((Mem){RSP, (int32_t)off}, a->o.imm, a->size);
            else copy_mem((Mem){RSP, (int32_t)off}, addr(a->o, R11), a->size);
        }
        off += (a->size + 7) / 8 * 8;
    }
}

static void pop_args(int area) {
    if (area) {
        op_rr(0, true, OPC(0x81), 0, RSP);  // add rsp, imm32
        b4(area);
    }
}

static void gen_ccall(Ins *i) {
    static const int iregs[] = {RDI, RSI, RDX, RCX, R8, R9};
    int ni = 0, nf = 0;
    for (int k = 0; k < i->nargs; k++) {
        IRArg *a = &i->args[k];
        if (a->cls == CLS_FLOAT) {
            if (nf >= 8) fatal("too many float arguments to %s", i->sym);
            load_float(nf++, a->o, a->size, R11);
        } else {
            if (ni >= 6) fatal("more than 6 integer arguments to C function %s", i->sym);
            load_op(iregs[ni++], a->o, a->size, a->sign, R11);
        }
    }
    mov_imm(RAX, nf);  // variadic functions read al
    call_sym(i->sym);
    if (i->ret_cls == CLS_INT && i->ret_size > 0) store(addr(i->dst, R11), RAX, i->ret_size);
    if (i->ret_cls == CLS_FLOAT) sse_store(addr(i->dst, R11), 0, i->ret_size);
}

void x86_gen(IRFunc *f, MCode *mc) {
    M = mc;
    F = f;
    // frame layout
    int64_t off = 0;
    for (int i = 0; i < f->nslots; i++) {
        Slot *s = &f->slots[i];
        if (s->param_off >= 0) continue;
        off -= s->size;
        int64_t al = s->align > 16 ? 16 : s->align;
        off = -((-off + al - 1) / al * al);
        s->frame_off = off;
    }
    int64_t frame = (-off + 15) / 16 * 16;
    if (frame > 0x7fffffff) fatal("function %s needs too much stack", f->name);
    // align functions to 16
    while (M->len % 16) b1(0xCC);
    // prologue
    b1(0x55);                                 // push rbp
    op_rr(0, true, OPC(0x89), RSP, RBP);       // mov rbp, rsp
    if (frame) {
        op_rr(0, true, OPC(0x81), 5, RSP);
        b4((int32_t)frame);
    }
    label_pos = xmalloc((f->nlabels + 1) * sizeof(int));
    for (int i = 0; i <= f->nlabels; i++) label_pos[i] = -1;
    nlfix = 0;
    for (int n = 0; n < f->nins; n++) {
        Ins *i = &f->ins[n];
        switch (i->op) {
        case IR_MOV: {
            if (i->a.kind == OP_IMM) {
                Mem d = addr(i->dst, R11);
                if (i->size <= 8) store_imm(d, i->a.imm, i->size);
                else fatal("internal error: wide immediate");
                break;
            }
            Mem s = addr(i->a, R10);
            Mem d = addr(i->dst, R11);
            copy_mem(d, s, i->size);
            break;
        }
        case IR_ZERO: zero_mem(addr(i->dst, R11), i->size); break;
        case IR_LEA: {
            Mem s = addr(i->a, R10);
            lea_r(RAX, s);
            store(addr(i->dst, R11), RAX, 8);
            break;
        }
        case IR_BIN: gen_bin(i); break;
        case IR_UN: {
            int size = i->size;
            if (i->flags & IRF_FLOAT) {
                load_op(RAX, i->a, size, false, R11);
                if (size == 4) {
                    op_rr(0, false, OPC(0x81), 6, RAX);  // xor eax, imm32
                    b4((int32_t)0x80000000);
                } else {
                    mov_imm(RCX, (int64_t)0x8000000000000000ULL);
                    op_rr(0, true, OPC(0x31), RCX, RAX);
                }
            } else {
                load_op(RAX, i->a, size, i->flags & IRF_SIGNED, R11);
                if (i->bop == UN_NEG) op_rr(0, true, OPC(0xF7), 3, RAX);
                else if (i->flags & 0x100) {
                    op_rr(0, false, OPC(0x83), 6, RAX);  // xor eax, 1
                    b1(1);
                } else op_rr(0, true, OPC(0xF7), 2, RAX);
            }
            store(addr(i->dst, R11), RAX, size);
            break;
        }
        case IR_CAST: gen_cast(i); break;
        case IR_LABEL: label_pos[i->label] = M->len; break;
        case IR_JMP:
            b1(0xE9);
            jump_to(i->label);
            break;
        case IR_JZ:
        case IR_JNZ:
            load_op(RAX, i->a, 1, false, R11);
            op_rr(0, false, OPC(0x85), RAX, RAX);
            b1(0x0F);
            b1(i->op == IR_JZ ? 0x84 : 0x85);
            jump_to(i->label);
            break;
        case IR_CALL: {
            int area = arg_area(i);
            push_args(i, area);
            b1(0xE8);
            fixup(0, i->fn, NULL);
            pop_args(area);
            break;
        }
        case IR_CALLI: {
            int area = arg_area(i);
            push_args(i, area);
            load_op(RAX, i->a, 8, false, R11);
            op_rr(0, false, OPC(0xFF), 2, RAX);  // call rax
            pop_args(area);
            break;
        }
        case IR_CCALL: gen_ccall(i); break;
        case IR_FNADDR:
        case IR_DATA:
        case IR_STATICADDR:
            b1(0x48);
            b1(0x8D);
            b1(0x05);  // lea rax, [rip + x]
            fixup(i->op == IR_FNADDR ? 0 : i->op == IR_DATA ? 1 : 3, i->fn, NULL);
            store(addr(i->dst, R11), RAX, 8);
            break;
        case IR_RET:
            b1(0xC9);  // leave
            b1(0xC3);
            break;
        case IR_TRAP:
            b1(0x0F);
            b1(0x0B);
            break;
        default: fatal("internal error: IR op %d", i->op);
        }
    }
    // falling off the end returns
    b1(0xC9);
    b1(0xC3);
    for (int k = 0; k < nlfix; k++) {
        int target = label_pos[lfix[k].label];
        if (target < 0) fatal("internal error: undefined label in %s", f->name);
        int32_t rel = target - (lfix[k].at + 4);
        memcpy(M->code + lfix[k].at, &rel, 4);
    }
    free(label_pos);
}
