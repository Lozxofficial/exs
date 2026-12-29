// Bytecode instructions. Each is an opcode followed by its operands (int32).
#pragma once

#define OPS(X)                                                                                                   \
    X(NOP, 0) X(PUTNIL, 0) X(PUTTRUE, 0) X(PUTFALSE, 0) X(PUTSELF, 0) X(PUTOBJ, 1) X(PUTSTR, 1) X(POP, 0)       \
    X(DUP, 0) X(SWAP, 0) X(TOPN, 1) X(SETN, 1) X(ADJUST, 1) X(GETLOCAL, 2) X(SETLOCAL, 2) X(GETIVAR, 1)          \
    X(SETIVAR, 1) X(GETCVAR, 1) X(SETCVAR, 1) X(GETGVAR, 1) X(SETGVAR, 1) X(GETCONST, 1) X(GETCONST_FROM, 1)    \
    X(GETCONST_TOP, 1) X(SETCONST, 1) X(SETCONST_FROM, 1) X(NEWARRAY, 1) X(NEWHASH, 1) X(HASHSET, 0)            \
    X(HASHMERGE, 0) X(NEWRANGE, 1) X(CONCATSTR, 1) X(TOSTR, 0) X(SPLATARRAY, 0) X(CONCATARRAY, 0) X(ARYPUSH, 0) \
    X(EXPANDARRAY, 3) X(SEND, 4) X(SUPER, 3) X(YIELD, 2) X(JUMP, 1) X(BRANCHIF, 1) X(BRANCHUNLESS, 1)           \
    X(BRANCHNIL, 1) X(LEAVE, 0) X(RETURN, 0) X(BREAK, 0) X(NEXT, 0) X(RERAISE, 0) X(DEFMETHOD, 2)               \
    X(DEFSMETHOD, 2) X(DEFCLASS, 3) X(SCLASS, 1) X(LAMBDA, 1) X(ENSURE_END, 1) X(DEFINED, 2) X(OPT_BIN, 2)      \
    X(OPT_NOT, 0) X(GETSPECIAL, 1) X(CHECKMATCH, 1) X(ALIAS, 2) X(UNDEF, 1) X(JUMP_IF_SET, 2) X(XSTR, 0)

#define OP_ENUM(n, a) OP_##n,
enum { OPS(OP_ENUM) OP_COUNT };
#undef OP_ENUM

// SEND flags
#define CF_SPLAT 1    // the arguments are one array to spread
#define CF_BLOCKARG 2 // the top of the stack is a &block argument
#define CF_FCALL 4    // no explicit receiver
#define CF_VCALL 8
#define CF_SAFE 16

// OPT_BIN operators
enum { B_PLUS, B_MINUS, B_MUL, B_DIV, B_MOD, B_LT, B_LE, B_GT, B_GE, B_EQ, B_NEQ, B_LTLT, B_AREF, B_AND, B_OR };

// DEFINED kinds
enum { D_IVAR, D_GVAR, D_CVAR, D_CONST, D_FCALL, D_CALL, D_YIELD, D_SUPER };

// DEFCLASS flags
#define DC_SUPER 1
#define DC_SCOPE 2
#define DC_MODULE 4

extern const char *op_names[];
extern const int op_len[];
