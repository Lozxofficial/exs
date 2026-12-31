// The IR: functions over stack slots, independent of the target. Every value
// lives in memory (a slot, a place behind a pointer, or static data); each
// instruction names its operand size. A backend (x86.c) turns it into
// machine code; another architecture needs only another backend.
//
// Calling convention between Rust functions: the caller builds an argument
// area: the address the result goes to (8 bytes), for closures the address
// of the closure's environment (8 bytes), then each argument, each starting
// at a multiple of 8. The callee sees its parameters as slots in that area.
// Calls into the runtime (IR_CCALL) use the platform's C convention.
#ifndef RUSTC_IR_H
#define RUSTC_IR_H
#include <stdint.h>

enum { OP_NONE, OP_SLOT, OP_DEREF, OP_IMM, OP_STATIC };

typedef struct Opnd {
    int kind;
    int slot;        // OP_SLOT/OP_DEREF: the slot (OP_DEREF: holding the pointer); OP_STATIC: static index
    int64_t off;     // byte offset into the place
    int64_t ptr_off; // OP_DEREF: where in the slot the pointer is
    int64_t imm;     // OP_IMM
} Opnd;

enum {
    IR_MOV = 1,  // dst <- a (size bytes; a may be an immediate when size <= 8)
    IR_LEA,      // dst (8 bytes) <- address of a
    IR_BIN,      // dst <- a bop b (size: operand size; comparisons write 1 byte)
    IR_UN,       // dst <- uop a
    IR_CAST,     // dst (size2, flags2) <- a (size, flags)
    IR_LABEL,    // label
    IR_JMP,      // goto label
    IR_JZ,       // if a (1 byte) == 0 goto label
    IR_JNZ,
    IR_CALL,     // call fn (instance index); args[0] is the result address
    IR_CALLI,    // call through the pointer in a
    IR_CCALL,    // call the C function sym; result (if any) into dst
    IR_FNADDR,   // dst <- address of fn
    IR_DATA,     // dst <- address of read-only data blob `fn`
    IR_STATICADDR, // dst <- address of static `fn`
    IR_RET,
    IR_TRAP,
    IR_ZERO,     // dst <- 0 (size bytes)
    IR_COPYN,    // memcpy(*a, *b, *dst) via pointers held in slots: a=dst ptr, b=src ptr, dst=count (8 bytes)
};

enum { IRF_SIGNED = 1, IRF_FLOAT = 2 };
enum { CLS_INT, CLS_FLOAT, CLS_VOID };

typedef struct IRArg {
    Opnd o;
    int size;
    int cls;     // CCALL: CLS_INT / CLS_FLOAT
    int sign;    // CCALL: sign-extend narrow ints
} IRArg;

typedef struct Ins {
    int op;
    int bop;       // IR_BIN: BIN_*; IR_UN: UN_*
    int size;      // operand size
    int flags;     // IRF_*
    int size2;     // IR_CAST destination size
    int flags2;
    Opnd dst, a, b;
    int label;
    int fn;        // IR_CALL / IR_FNADDR: instance index; IR_DATA: blob index
    const char *sym;
    IRArg *args;
    int nargs;
    int area;      // IR_CALL/IR_CALLI: argument area size
    int ret_cls;   // IR_CCALL
    int ret_size;
    int line;
} Ins;

typedef struct Slot {
    int64_t size, align;
    int64_t param_off;  // >= 0: lives in the incoming argument area at this offset
    int64_t frame_off;  // backend: offset from the frame pointer
} Slot;

typedef struct IRFunc {
    const char *name;
    Slot *slots;
    int nslots, cap_slots;
    Ins *ins;
    int nins, cap_ins;
    int nlabels;
    int64_t param_area;
    int inst_idx;
} IRFunc;

typedef struct Blob {
    uint8_t *data;
    int64_t len;
    int64_t align;
} Blob;

extern Blob *blobs;
extern int nblobs;
int add_blob(const void *data, int64_t len, int64_t align);

typedef struct StaticVar {
    int64_t size, align, off;
    const char *name;
} StaticVar;
extern StaticVar *statics;
extern int nstatics;

// x86.c
typedef struct Fixup {
    int at;      // offset in code of the rel32/abs64
    int kind;    // 0 rel32 to function, 1 rel32 to blob, 2 rel32 to C symbol, 3 rel32 to static
    int target;  // instance index / blob index / static index
    const char *sym;
} Fixup;

typedef struct MCode {
    uint8_t *code;
    int len, cap;
    Fixup *fix;
    int nfix, capfix;
    int *fn_off;  // per instance: offset of its code, -1 if none
    int nfn;
} MCode;

void x86_gen(IRFunc *f, MCode *mc);
void ir_dump(IRFunc *f, FILE *out);

#endif
