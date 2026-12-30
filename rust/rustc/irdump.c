// --emit=ir: the IR as text, for debugging the compiler.
#include "rustc.h"

static void opnd(FILE *f, Opnd o) {
    switch (o.kind) {
    case OP_NONE: fprintf(f, "-"); break;
    case OP_SLOT: fprintf(f, "s%d+%lld", o.slot, (long long)o.off); break;
    case OP_DEREF: fprintf(f, "[s%d+%lld]+%lld", o.slot, (long long)o.ptr_off, (long long)o.off); break;
    case OP_IMM: fprintf(f, "$%lld", (long long)o.imm); break;
    case OP_STATIC: fprintf(f, "static%d+%lld", o.slot, (long long)o.off); break;
    }
}

static const char *names[] = {"?", "mov", "lea", "bin", "un", "cast", "label", "jmp", "jz", "jnz", "call", "calli",
                              "ccall", "fnaddr", "data", "staticaddr", "ret", "trap", "zero", "copyn"};

void ir_dump(IRFunc *fn, FILE *f) {
    fprintf(f, "fn %s (params %lld bytes)\n", fn->name, (long long)fn->param_area);
    for (int i = 0; i < fn->nslots; i++)
        fprintf(f, "  s%d: %lld bytes%s\n", i, (long long)fn->slots[i].size, fn->slots[i].param_off >= 0 ? " (param)" : "");
    for (int i = 0; i < fn->nins; i++) {
        Ins *in = &fn->ins[i];
        if (in->op == IR_LABEL) {
            fprintf(f, " L%d:\n", in->label);
            continue;
        }
        fprintf(f, "    %s", names[in->op]);
        if (in->op == IR_BIN || in->op == IR_UN) fprintf(f, ".%d", in->bop);
        fprintf(f, " size=%d ", in->size);
        opnd(f, in->dst);
        fprintf(f, ", ");
        opnd(f, in->a);
        fprintf(f, ", ");
        opnd(f, in->b);
        if (in->op == IR_JMP || in->op == IR_JZ || in->op == IR_JNZ) fprintf(f, " -> L%d", in->label);
        if (in->op == IR_CALL || in->op == IR_FNADDR) fprintf(f, " fn%d", in->fn);
        if (in->op == IR_CCALL) fprintf(f, " %s", in->sym);
        for (int k = 0; k < in->nargs; k++) {
            fprintf(f, " (");
            opnd(f, in->args[k].o);
            fprintf(f, ":%d)", in->args[k].size);
        }
        fprintf(f, "\n");
    }
}
