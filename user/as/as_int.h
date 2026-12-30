// The assembler's insides, shared by as.c (lines, directives, expressions,
// sections, symbols, layout and ELF output) and the architecture part (x86.c:
// operand syntax and instruction encoding).
#ifndef EXS_AS_INT_H
#define EXS_AS_INT_H

#include <stdint.h>
#include <stddef.h>

typedef struct Asm Asm;
typedef struct Sym Sym;
typedef struct Expr Expr;

// Relocation modifiers written after a symbol: foo@PLT, foo@GOTPCREL, ...
enum { MOD_NONE, MOD_PLT, MOD_GOTPCREL, MOD_GOT, MOD_TPOFF, MOD_GOTTPOFF, MOD_TLSGD, MOD_TLSLD, MOD_DTPOFF };

// An evaluated expression: off + sym - minus. sym and minus are NULL when the
// value is a plain number.
typedef struct {
    int64_t off;
    Sym *sym, *minus;
    int mod;
} Val;

// Places in an instruction the assembler fills in once addresses are known.
enum {
    FIX_ABS,   // the value itself (data, absolute addresses)
    FIX_ABS_S, // the same, read sign-extended by the CPU (imm32/disp32 in 64-bit code)
    FIX_ABS_U, // the same, read zero-extended
    FIX_PC,    // the value minus the address of the end of the instruction
};

typedef struct {
    int pos, size, kind;
    int branch; // a branch target: 1 call, 2 jmp/jcc (PLT32 when it goes to another file)
    Val v;
} Fix;

typedef struct {
    uint8_t b[24];
    int len;
    Fix fix[3];
    int nfix;
    int relaxable; // a jmp/jcc whose short (rel8) form this is, or could be
    int rex;       // it has a REX prefix
} Enc;

// --- given by as.c ---
Expr *as_parse_expr(Asm *a, const char *s, const char *end); // NULL after reporting an error
Val as_eval(Asm *a, Expr *e);
int as_expr_is_const(Asm *a, Expr *e); // no symbols other than constants defined so far
void as_error(Asm *a, const char *fmt, ...);
void *as_alloc(Asm *a, size_t n); // zeroed, freed with the assembler
int as_intel(Asm *a);             // .intel_syntax in effect

// --- given by the architecture (x86.c) ---
// Parses one instruction (mnemonic and operand text) into an opaque record,
// or reports an error and returns NULL.
void *arch_parse(Asm *a, const char *mnem, const char *ops);
// Encodes it. `long_branch` asks for the long form of a relaxable branch.
// Returns 0, or -1 after reporting an error.
int arch_encode(Asm *a, void *insn, int long_branch, Enc *out);
// The multi-byte no-op filling `n` bytes of code (n <= 15) for alignment.
void arch_nops(uint8_t *out, int n);

#endif
