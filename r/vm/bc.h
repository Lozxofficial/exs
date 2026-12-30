// Bytecode of the exs R VM. Each instruction is an opcode followed by its
// operands (32-bit ints). Operands named k index the code object's constants.
#ifndef EXS_R_BC_H
#define EXS_R_BC_H

enum {
    OP_CONST,     // k            push consts[k]
    OP_NULL,      //              push NULL
    OP_GETVAR,    // k            push the value of symbol consts[k]
    OP_GETFUN,    // k            push the function named consts[k]
    OP_SETVAR,    // k            bind the top value to consts[k] (value stays)
    OP_SETVAR2,   // k            <<-
    OP_POP,
    OP_JMP,       // a
    OP_BRIFNOT,   // a k          pop a condition; jump if FALSE (consts[k]: the call for errors)
    OP_LAND1,     // a k
    OP_LAND2,     // k
    OP_LOR1,      // a k
    OP_LOR2,      // k
    OP_MKCLOS,    // k            consts[k]: a `function` call
    OP_CALL,      // k            the function is on the stack; consts[k]: call site
    OP_CALLB,     // k n flags    n argument values on the stack above the function name's slot
    OP_DOTS,      //              push the forced values of ... (as a DOTS list)
    OP_RETURN,
    OP_INVISIBLE,
    OP_VISIBLE,
    OP_FORPREP,   //              seq on the stack: push a counter
    OP_FORSTEP,   // a k          next element into consts[k], or jump to a
    OP_JMPSP,     // a depth      drop the stack to depth, then jump
    OP_POPN,      // n
    OP_PICK,      // depth        push a copy of stack slot depth (from the frame base)
    OP_BREAKERR,  //              break/next outside a loop
    OP_DOLLAR,    // k            pop x, push x$name (consts[k] a CHAR)
    OP_RMVAR,     // k            remove consts[k] from the frame
    OP_COUNT
};

#define CALLB_ASSIGN 1   // a replacement function called by a complex assignment

#endif
