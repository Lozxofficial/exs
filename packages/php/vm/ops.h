// Bytecode: each instruction is an opcode word followed by its operands.
// The comment gives the operands and the stack effect.
#ifndef EXS_PHP_OPS_H
#define EXS_PHP_OPS_H

#define OPS(X) \
    X(NOP, 0)          /* */ \
    X(CONST, 1)        /* k: push consts[k] */ \
    X(NULL, 0) X(TRUE, 0) X(FALSE, 0) \
    X(INT, 1)          /* i: push i */ \
    X(POP, 0) X(DUP, 0) X(SWAP, 0) \
    X(LOAD, 1)         /* slot: push local (warns if undefined) */ \
    X(LOADQ, 1)        /* slot: push local, quietly */ \
    X(STORE, 1)        /* slot: pop into local */ \
    X(ASSIGN, 1)       /* slot: top into local, keep it */ \
    X(THIS, 0) \
    X(LV_LOCAL, 1)     /* slot: reg = &local */ \
    X(LV_THIS, 0) \
    X(LV_TMP, 1)       /* off: reg = &sp[-off] */ \
    X(LV_DIM, 1)       /* off: reg = &(*reg)[sp[-off]], creating */ \
    X(LV_APPEND, 0)    /* reg = &(*reg)[] */ \
    X(LV_PROP, 1)      /* k: reg = &(*reg)->consts[k] */ \
    X(LV_PROPX, 1)     /* off: property named by sp[-off] */ \
    X(LV_SPROP, 2)     /* cls k */ \
    X(LV_VV, 1)        /* off: the variable named by sp[-off] */ \
    X(ASSIGN_LV, 1)    /* n: [v keys*n] -> [v], *reg = v */ \
    X(ASSIGNOP_LV, 2)  /* op n: [v keys*n] -> [*reg op= v] */ \
    X(INCDEC_LV, 2)    /* kind n: [keys*n] -> [result] */ \
    X(REF_LV, 1)       /* n: [keys*n] -> [ref to *reg] */ \
    X(ASSIGNREF_LV, 1) /* n: [ref keys*n] -> [value] */ \
    X(UNSET_DIM, 2)    /* off n: unset (*reg)[sp[-off]], pop n */ \
    X(UNSET_PROP, 2)   /* k n */ \
    X(UNSET_LOCAL, 1) \
    X(INCL, 1) X(DECL, 1) /* slot: ++/-- a local, no result */ \
    X(DIM, 0) X(DIMQ, 0)  /* [base key] -> [elem] */ \
    X(PROP, 1) X(PROPQ, 1) /* k: [obj] -> [prop] */ \
    X(PROPX, 0) X(PROPXQ, 0) /* [obj name] -> [prop] */ \
    X(SPROP, 2) X(SPROPQ, 2) /* cls k */ \
    X(CCONST, 2)       /* cls k */ \
    X(CONSTANT, 2)     /* k cache */ \
    X(LOAD_VV, 0) X(LOAD_VVQ, 0) /* [name] -> [value] */ \
    X(NULLSAFE, 1)     /* t: if top is null, jump to t */ \
    X(ADD, 0) X(SUB, 0) X(MUL, 0) X(DIV, 0) X(MOD, 0) X(POW, 0) X(CONCAT, 0) \
    X(BAND, 0) X(BOR, 0) X(BXOR, 0) X(SHL, 0) X(SHR, 0) \
    X(EQ, 0) X(NE, 0) X(IDENT, 0) X(NIDENT, 0) X(LT, 0) X(LE, 0) X(GT, 0) X(GE, 0) X(CMP, 0) \
    X(NOT, 0) X(NEG, 0) X(PLUS, 0) X(BNOT, 0) X(BOOL, 0) \
    X(CAST, 1)         /* type letter */ \
    X(INSTANCEOF, 1)   /* cls */ \
    X(JMP, 1) X(JZ, 1) X(JNZ, 1) \
    X(JNZ_KEEP, 1)     /* t: truthy: jump keeping it; else pop */ \
    X(JNN_KEEP, 1)     /* t: not null: jump keeping it; else pop */ \
    X(ECHO, 0) \
    X(ROPE, 1)         /* n: concatenate n values */ \
    X(ARR_NEW, 1) X(ARR_PUSH, 0) X(ARR_SET, 0) X(ARR_SPREAD, 0) X(ARR_PUSH_REF, 0) X(ARR_SET_REF, 0) \
    X(CALL, 3)         /* k argc cache: call function consts[k] */ \
    X(CALL_DYN, 1)     /* argc: [callable args] */ \
    X(CALL_M, 2)       /* k argc: [obj args] */ \
    X(CALL_MX, 1)      /* argc: [obj name args] */ \
    X(CALL_S, 3)       /* cls k argc: [args] (cls -4: [class args]) */ \
    X(NEW, 2)          /* cls argc */ \
    X(RET, 0) X(RET_NULL, 0) \
    X(RECV_DEF, 2)     /* i t: if argument i was passed, jump to t */ \
    X(CLOSURE, 2)      /* k nuses: [uses] -> [closure] */ \
    X(MKCLOSURE, 0)    /* [callable] -> [Closure] */ \
    X(ITER_INIT, 1)    /* slot: [subject] -> [] */ \
    X(ITER_INIT_REF, 2) /* slot n: [keys] -> [], iterate *reg by reference */ \
    X(ITER_NEXT, 3)    /* slot t withkey: -> [value] or [value key], or jump to t */ \
    X(ITER_FREE, 1) \
    X(THROW, 0) \
    X(CATCH, 3)        /* cls slot t: the pending exception is a cls: into slot, else jump to t */ \
    X(RETHROW, 0) \
    X(FIN_CLEAR, 1)    /* st */ \
    X(FIN_EXC, 2)      /* st val: keep the pending exception for after finally */ \
    X(FIN_RET, 2)      /* st val: [v] keep a return for after finally */ \
    X(FIN_END, 5)      /* st val ost oval otarget */ \
    X(GLOBAL, 2)       /* slot k: bind local to the global named consts[k] */ \
    X(STATIC_BIND, 3)  /* slot idx t: bound already: jump to t */ \
    X(STATIC_INIT, 2)  /* slot idx: [v] */ \
    X(ISSET, 0) X(EMPTY, 0) \
    X(CLONE, 0) X(EXIT, 0) X(INCLUDE, 1) \
    X(MATCH_ERR, 0) \
    X(SILENCE, 1) \
    X(ISSET_PROP, 1)   /* k: [obj] -> [true, or null when $obj->k is not set] */ \
    X(TOFLOAT, 0)      /* [v] -> [v as float if it is an int] */ \
    X(COERCE_F, 1)     /* slot: local slot as float if it holds an int */ \
    X(DEFINE, 2)       /* k kind: [v] define constant consts[k]; kind 1000 global, else a class member */ \
    X(YIELD, 1)        /* haskey: [v] or [v k] -> [sent] */ \
    X(YIELD_FROM, 0) \
    X(FUNC_ARGS, 0) X(FUNC_NUM_ARGS, 0) \
    X(CALLED_CLASS, 0) \
    X(COMPACT, 1)      /* n: [names*n] -> [array] */ \
    X(EXTRACT, 0)      /* [array] -> [count] */ \
    X(GET_DEFINED_VARS, 0)

enum {
#define X(name, n) OP_##name,
    OPS(X)
#undef X
    OP_COUNT
};

// class operands
#define CLS_SELF -1
#define CLS_PARENT -2
#define CLS_STATIC -3
#define CLS_DYN -4 // taken from the stack

#endif
