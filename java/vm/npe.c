// Helpful NullPointerException messages (JEP 358), worded as HotSpot words
// them. The message names the action that failed and, when it can, where
// the null came from:
//
//   Cannot invoke "String.length()" because "<local1>" is null
//   Cannot read field "next" because the return value of "Node.find(int)" is null
//
// The source comes from a data-flow pass over the method's bytecode that
// records, for each operand stack entry at each instruction, which
// instruction pushed it (or that paths disagree). Locals are named from
// LocalVariableTable when the class has one (javac -g), and otherwise as
// this, <parameterN> or <localN>, as HotSpot does.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jvm.h"

enum { MAX_DETAIL = 5, UNKNOWN = -1 };

typedef struct {
    bool reached;
    int size;
    int *slots;       // max_stack entries: the pc of the pushing instruction, or UNKNOWN
    uint8_t *written; // a bit per local: stored to on some path here
} State;

typedef struct {
    Method *m;
    State *at; // per pc
    int nbytes; // of a written mask
    int *work;  // pcs to visit
    int nwork;
    bool *queued;
} Flow;

typedef struct {
    char *s;
    size_t len, cap;
} Buf;

static void put(Buf *b, const char *fmt, ...) {
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int n = vsnprintf(b->s + b->len, b->cap - b->len, fmt, ap);
        va_end(ap);
        if (n < 0) return;
        if (b->len + n < b->cap) {
            b->len += n;
            return;
        }
        b->cap = (b->len + n + 1) * 2;
        b->s = xrealloc(b->s, b->cap);
    }
}

static int u2at(const uint8_t *p) {
    return p[0] << 8 | p[1];
}

static int32_t s4at(const uint8_t *p) {
    return (int32_t)((uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]);
}

// the length of the instruction at pc
static int insn_len(const uint8_t *code, int pc) {
    static const uint8_t len[256] = {
        [0x10] = 2, [0x11] = 3, [0x12] = 2, [0x13] = 3, [0x14] = 3, [0x15] = 2, [0x16] = 2, [0x17] = 2, [0x18] = 2,
        [0x19] = 2, [0x36] = 2, [0x37] = 2, [0x38] = 2, [0x39] = 2, [0x3a] = 2, [0x84] = 3, [0xa9] = 2, [0xb2] = 3,
        [0xb3] = 3, [0xb4] = 3, [0xb5] = 3, [0xb6] = 3, [0xb7] = 3, [0xb8] = 3, [0xb9] = 5, [0xba] = 5, [0xbb] = 3,
        [0xbc] = 2, [0xbd] = 3, [0xc0] = 3, [0xc1] = 3, [0xc5] = 4, [0xc6] = 3, [0xc7] = 3, [0xc8] = 5, [0xc9] = 5,
    };
    uint8_t op = code[pc];
    if (op >= 0x99 && op <= 0xa8) return 3;
    if (op == 0xaa) {
        int p = (pc + 4) & ~3;
        return p - pc + 12 + 4 * (s4at(code + p + 8) - s4at(code + p + 4) + 1);
    }
    if (op == 0xab) {
        int p = (pc + 4) & ~3;
        return p - pc + 8 + 8 * s4at(code + p + 4);
    }
    if (op == 0xc4) return code[pc + 1] == 0x84 ? 6 : 4;
    return len[op] ? len[op] : 1;
}

static int desc_size(const char *d) {
    return d[0] == 'J' || d[0] == 'D' ? 2 : d[0] == 'V' ? 0 : 1;
}

static const char *utf8(Class *c, int i) {
    return c->cp[i].v.utf8;
}

// a Fieldref, Methodref or InvokeDynamic entry's name and descriptor
static void ref_nat(Class *c, int i, const char **name, const char **desc) {
    int nat = c->cp[i].b;
    *name = utf8(c, c->cp[nat].a);
    *desc = utf8(c, c->cp[nat].b);
}

static const char *ref_class(Class *c, int i) {
    return utf8(c, c->cp[c->cp[i].a].a);
}

// --- the data-flow pass ---

static void merge(Flow *fl, int pc, const State *from) {
    if (pc < 0 || pc >= (int)fl->m->code_len) return;
    State *to = &fl->at[pc];
    bool changed = false;
    if (!to->reached) {
        to->reached = true;
        to->size = from->size;
        memcpy(to->slots, from->slots, from->size * sizeof(int));
        memcpy(to->written, from->written, fl->nbytes);
        changed = true;
    } else {
        int n = to->size < from->size ? to->size : from->size;
        if (to->size != from->size) {
            to->size = n; // not in verified code
            changed = true;
        }
        for (int i = 0; i < n; i++)
            if (to->slots[i] != from->slots[i] && to->slots[i] != UNKNOWN) {
                to->slots[i] = UNKNOWN;
                changed = true;
            }
        for (int i = 0; i < fl->nbytes; i++)
            if (from->written[i] & ~to->written[i]) {
                to->written[i] |= from->written[i];
                changed = true;
            }
    }
    if (changed && !fl->queued[pc]) {
        fl->queued[pc] = true;
        fl->work[fl->nwork++] = pc;
    }
}

static void wrote(Flow *fl, State *s, int slot, int n) {
    for (int i = slot; i < slot + n && i < fl->m->max_locals; i++) s->written[i >> 3] |= 1 << (i & 7);
}

// runs the instruction at pc on s; false when control does not go on to the next one
static bool step(Flow *fl, int pc, State *s, int *targets, int *ntargets) {
    Method *m = fl->m;
    Class *c = m->cls;
    const uint8_t *code = m->code, *p = code + pc;
    int max = m->max_stack;
    uint8_t op = *p;
    int pop = 0, push = 0;
    *ntargets = 0;
#define POP(n) (pop = (n))
#define PUSH(n) (push = (n))
    switch (op) {
    case 0x00: break;
    case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
    case 0x0b: case 0x0c: case 0x0d: case 0x10: case 0x11: case 0x12: case 0x13:
        PUSH(1);
        break;
    case 0x09: case 0x0a: case 0x0e: case 0x0f: case 0x14:
        PUSH(2);
        break;
    case 0x15: case 0x17: case 0x19: PUSH(1); break;
    case 0x16: case 0x18: PUSH(2); break;
    default:
        if (op >= 0x1a && op <= 0x2d) {
            PUSH((op - 0x1a) / 4 == 1 || (op - 0x1a) / 4 == 3 ? 2 : 1);
            break;
        }
        if (op >= 0x3b && op <= 0x4e) {
            int t = (op - 0x3b) / 4, size = t == 1 || t == 3 ? 2 : 1;
            POP(size);
            wrote(fl, s, (op - 0x3b) % 4, size);
            break;
        }
        if (op >= 0x60 && op <= 0x73) {
            int size = (op - 0x60) % 4 == 1 || (op - 0x60) % 4 == 3 ? 2 : 1;
            POP(2 * size);
            PUSH(size);
            break;
        }
        if (op >= 0x74 && op <= 0x77) {
            int size = op == 0x75 || op == 0x77 ? 2 : 1;
            POP(size);
            PUSH(size);
            break;
        }
        if (op >= 0x78 && op <= 0x7d) {
            bool wide = (op - 0x78) & 1;
            POP(wide ? 3 : 2);
            PUSH(wide ? 2 : 1);
            break;
        }
        if (op >= 0x7e && op <= 0x83) {
            bool wide = (op - 0x7e) & 1;
            POP(wide ? 4 : 2);
            PUSH(wide ? 2 : 1);
            break;
        }
        return false; // jsr, ret and unknown opcodes end the path
    case 0x2e: case 0x30: case 0x32: case 0x33: case 0x34: case 0x35: POP(2); PUSH(1); break;
    case 0x2f: case 0x31: POP(2); PUSH(2); break;
    case 0x36: case 0x38: case 0x3a: POP(1); wrote(fl, s, p[1], 1); break;
    case 0x37: case 0x39: POP(2); wrote(fl, s, p[1], 2); break;
    case 0x4f: case 0x51: case 0x53: case 0x54: case 0x55: case 0x56: POP(3); break;
    case 0x50: case 0x52: POP(4); break;
    case 0x57: POP(1); break;
    case 0x58: POP(2); break;
    case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f: {
        // the stack shuffles copy the entries' sources
        int n = s->size, *v = s->slots;
        int need[] = {1, 2, 3, 2, 3, 4, 2};
        int add[] = {1, 1, 1, 2, 2, 2, 0};
        int k = op - 0x59;
        if (n < need[k] || n + add[k] > max) return false;
        int a = v[n - 1], b = n >= 2 ? v[n - 2] : 0, cc = n >= 3 ? v[n - 3] : 0, d = n >= 4 ? v[n - 4] : 0;
        switch (op) {
        case 0x59: v[n] = a; break;
        case 0x5a: v[n - 2] = a, v[n - 1] = b, v[n] = a; break;
        case 0x5b: v[n - 3] = a, v[n - 2] = cc, v[n - 1] = b, v[n] = a; break;
        case 0x5c: v[n] = b, v[n + 1] = a; break;
        case 0x5d: v[n - 3] = b, v[n - 2] = a, v[n - 1] = cc, v[n] = b, v[n + 1] = a; break;
        case 0x5e: v[n - 4] = b, v[n - 3] = a, v[n - 2] = d, v[n - 1] = cc, v[n] = b, v[n + 1] = a; break;
        case 0x5f: v[n - 1] = b, v[n - 2] = a; break;
        }
        s->size += add[k];
        return true;
    }
    case 0x84: wrote(fl, s, p[1], 1); break;
    case 0x85: case 0x87: case 0x8c: case 0x8d: POP(1); PUSH(2); break;
    case 0x86: case 0x8b: case 0x91: case 0x92: case 0x93: POP(1); PUSH(1); break;
    case 0x88: case 0x89: case 0x8e: case 0x90: POP(2); PUSH(1); break;
    case 0x8a: case 0x8f: POP(2); PUSH(2); break;
    case 0x94: case 0x97: case 0x98: POP(4); PUSH(1); break;
    case 0x95: case 0x96: POP(2); PUSH(1); break;
    case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e: case 0xc6: case 0xc7:
        POP(1);
        targets[(*ntargets)++] = pc + (int16_t)u2at(p + 1);
        break;
    case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4: case 0xa5: case 0xa6:
        POP(2);
        targets[(*ntargets)++] = pc + (int16_t)u2at(p + 1);
        break;
    case 0xa7: targets[(*ntargets)++] = pc + (int16_t)u2at(p + 1); goto jump;
    case 0xc8: targets[(*ntargets)++] = pc + s4at(p + 1); goto jump;
    case 0xaa: case 0xab: {
        if (s->size < 1) return false;
        s->size--;
        int a = (pc + 4) & ~3;
        targets[(*ntargets)++] = pc + s4at(code + a);
        return false; // the caller merges the other targets (see switch_targets)
    }
    case 0xac: case 0xad: case 0xae: case 0xaf: case 0xb0: case 0xb1: case 0xbf:
        return false;
    case 0xb2: case 0xb3: case 0xb4: case 0xb5: {
        const char *name, *desc;
        ref_nat(c, u2at(p + 1), &name, &desc);
        int size = desc_size(desc);
        if (op == 0xb2) PUSH(size);
        else if (op == 0xb3) POP(size);
        else if (op == 0xb4) POP(1), PUSH(size);
        else POP(1 + size);
        break;
    }
    case 0xb6: case 0xb7: case 0xb8: case 0xb9: case 0xba: {
        const char *name, *desc;
        ref_nat(c, u2at(p + 1), &name, &desc);
        int args = slot_count(desc);
        POP(args + (op == 0xb8 || op == 0xba ? 0 : 1));
        PUSH(desc_size(strrchr(desc, ')') + 1));
        break;
    }
    case 0xbb: PUSH(1); break;
    case 0xbc: case 0xbd: case 0xbe: case 0xc1: POP(1); PUSH(1); break;
    case 0xc0: break; // checkcast passes its operand through
    case 0xc2: case 0xc3: POP(1); break;
    case 0xc4: {
        uint8_t wop = p[1];
        int slot = u2at(p + 2);
        if (wop == 0x84) wrote(fl, s, slot, 1);
        else if (wop >= 0x15 && wop <= 0x19) PUSH(wop == 0x16 || wop == 0x18 ? 2 : 1);
        else if (wop >= 0x36 && wop <= 0x3a) {
            int size = wop == 0x37 || wop == 0x39 ? 2 : 1;
            POP(size);
            wrote(fl, s, slot, size);
        } else return false;
        break;
    }
    case 0xc5: POP(p[3]); PUSH(1); break;
    }
#undef POP
#undef PUSH
    if (s->size < pop || s->size - pop + push > max) return false;
    s->size -= pop;
    for (int i = 0; i < push; i++) s->slots[s->size++] = pc;
    return true;
jump:
    return false;
}

static void analyse(Flow *fl) {
    Method *m = fl->m;
    int n = m->code_len, ms = m->max_stack + 2;
    fl->nbytes = (m->max_locals + 7) / 8 + 1;
    fl->at = xcalloc(n, sizeof(State));
    int *slots = xcalloc((size_t)n * ms, sizeof(int));
    uint8_t *written = xcalloc((size_t)n * fl->nbytes, 1);
    for (int i = 0; i < n; i++) {
        fl->at[i].slots = slots + (size_t)i * ms;
        fl->at[i].written = written + (size_t)i * fl->nbytes;
    }
    fl->work = xmalloc((n + 1) * sizeof(int));
    fl->queued = xcalloc(n, 1);
    State s = {.slots = xcalloc(ms, sizeof(int)), .written = xcalloc(fl->nbytes, 1)};
    merge(fl, 0, &s);
    int targets[2];
    while (fl->nwork) {
        int pc = fl->work[--fl->nwork];
        fl->queued[pc] = false;
        State *at = &fl->at[pc];
        // a handler starts with the exception alone on the stack
        for (int h = 0; h < m->nhandlers; h++)
            if (pc >= m->handlers[h].start && pc < m->handlers[h].end) {
                State e = {.size = 1, .slots = s.slots, .written = s.written};
                e.slots[0] = UNKNOWN;
                memcpy(e.written, at->written, fl->nbytes);
                merge(fl, m->handlers[h].handler, &e);
            }
        s.size = at->size;
        memcpy(s.slots, at->slots, at->size * sizeof(int));
        memcpy(s.written, at->written, fl->nbytes);
        int nt;
        uint8_t op = m->code[pc];
        bool next = step(fl, pc, &s, targets, &nt);
        if (op == 0xaa || op == 0xab) {
            const uint8_t *code = m->code;
            int a = (pc + 4) & ~3;
            if (op == 0xaa) {
                int lo = s4at(code + a + 4), hi = s4at(code + a + 8);
                for (int k = 0; k <= hi - lo; k++) merge(fl, pc + s4at(code + a + 12 + 4 * k), &s);
            } else {
                int np = s4at(code + a + 4);
                for (int k = 0; k < np; k++) merge(fl, pc + s4at(code + a + 12 + 8 * k), &s);
            }
        }
        for (int k = 0; k < nt; k++) merge(fl, targets[k], &s);
        if (next) merge(fl, pc + insn_len(m->code, pc), &s);
    }
    free(s.slots);
    free(s.written);
}

static void flow_free(Flow *fl) {
    if (fl->at) {
        free(fl->at[0].slots);
        free(fl->at[0].written);
    }
    free(fl->at);
    free(fl->work);
    free(fl->queued);
}

// --- the words ---

static const char *external(const char *internal, char *buf, size_t size) {
    snprintf(buf, size, "%s", internal);
    for (char *q = buf; *q; q++)
        if (*q == '/') *q = '.';
    if (!strcmp(buf, "java.lang.Object")) return "Object";
    if (!strcmp(buf, "java.lang.String")) return "String";
    return buf;
}

// a descriptor's type in Java form, at *d, advancing past it
static void put_type(Buf *b, const char **d) {
    int dims = 0;
    while (**d == '[') dims++, (*d)++;
    static const char *prims[] = {['B'] = "byte",  ['C'] = "char", ['D'] = "double", ['F'] = "float",
                                  ['I'] = "int",   ['J'] = "long", ['S'] = "short",  ['Z'] = "boolean",
                                  ['V'] = "void"};
    if (**d == 'L') {
        const char *end = strchr(*d, ';');
        for (const char *q = *d + 1; q < end; q++) put(b, "%c", *q == '/' ? '.' : *q);
        *d = end + 1;
    } else {
        put(b, "%s", prims[(unsigned char)**d] ? prims[(unsigned char)**d] : "?");
        (*d)++;
    }
    while (dims--) put(b, "[]");
}

static void put_method(Buf *b, Class *c, int ref) {
    char buf[512];
    const char *name, *desc;
    ref_nat(c, ref, &name, &desc);
    put(b, "%s.%s(", external(ref_class(c, ref), buf, sizeof buf), name);
    Buf params = {0};
    put(&params, "");
    for (const char *d = desc + 1; *d && *d != ')';) {
        if (d != desc + 1) put(&params, ", ");
        put_type(&params, &d);
    }
    // HotSpot drops java.lang. from a parameter type that starts with
    // java.lang.Object or java.lang.String
    char *s = params.s;
    size_t len = params.len;
    for (size_t i = 0, o = 0; i <= len; i++, o++) {
        if (i == 0 || (i > 1 && s[i - 2] == ',' && s[i - 1] == ' '))
            if (i + 16 <= len && (!strncmp(s + i, "java.lang.Object", 16) || !strncmp(s + i, "java.lang.String", 16)))
                i += 10;
        s[o] = s[i];
    }
    put(b, "%s)", s);
    free(s);
}

static bool was_written(State *s, int slot) {
    return s->written[slot >> 3] & (1 << (slot & 7));
}

static void put_local(Buf *b, Method *m, int pc, int slot, bool is_param) {
    for (int i = 0; i < m->nvars; i++) {
        LocalVar *v = &m->vars[i];
        if (pc >= v->start && pc < v->start + v->length && v->slot == slot) {
            put(b, "%s", v->name);
            return;
        }
    }
    bool is_static = m->access & ACC_STATIC;
    if (!is_static && slot == 0 && is_param) {
        put(b, "this");
        return;
    }
    int cur = is_static ? 0 : 1, index = 1;
    bool found = false;
    for (const char *d = m->desc + 1; *d != ')'; index++) {
        int size = *d == 'J' || *d == 'D' ? 2 : 1;
        if (slot >= cur && slot < cur + size) {
            found = true;
            break;
        }
        cur += size;
        while (*d == '[') d++;
        d = *d == 'L' ? strchr(d, ';') + 1 : d + 1;
    }
    if (found && is_param) put(b, "<parameter%d>", index);
    else put(b, "<local%d>", slot);
}

static bool is_invoke(uint8_t op) {
    return op >= 0xb6 && op <= 0xb9;
}

// describes the stack entry `depth` below the top at pc; HotSpot's print_NPE_cause0
static bool cause(Buf *b, Flow *fl, int pc, int depth, int detail, bool inner, const char *prefix) {
    if (detail <= 0) return false;
    State *st = &fl->at[pc];
    if (!st->reached || depth >= st->size) return false;
    int src = st->slots[st->size - 1 - depth];
    if (src == UNKNOWN) return false;
    Method *m = fl->m;
    Class *c = m->cls;
    const uint8_t *p = m->code + src;
    uint8_t op = *p;
    bool wide = false;
    if (op == 0xc4) {
        wide = true;
        op = p[1];
    }
    if (detail == MAX_DETAIL && prefix && !is_invoke(op)) put(b, "%s", prefix);
    switch (op) {
    case 0x1a: case 0x1b: case 0x1c: case 0x1d:
        put_local(b, m, src, op - 0x1a, !was_written(st, op - 0x1a));
        return true;
    case 0x2a: case 0x2b: case 0x2c: case 0x2d:
        put_local(b, m, src, op - 0x2a, !was_written(st, op - 0x2a));
        return true;
    case 0x15: case 0x19: {
        int slot = wide ? u2at(p + 2) : p[1];
        put_local(b, m, src, slot, !was_written(st, slot));
        return true;
    }
    case 0x01: put(b, "null"); return true;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
        put(b, "%d", op - 0x03);
        return true;
    case 0x10: put(b, "%d", (int8_t)p[1]); return true;
    case 0x11: put(b, "%d", u2at(p + 1)); return true;
    case 0x2e: case 0x32:
        if (!cause(b, fl, src, 1, detail - 1, inner, 0)) put(b, "<array>");
        put(b, "[");
        if (!cause(b, fl, src, 0, detail - 1, true, 0)) put(b, "...");
        put(b, "]");
        return true;
    case 0xb2: {
        char buf[512];
        const char *name, *desc;
        int ref = u2at(p + 1);
        ref_nat(c, ref, &name, &desc);
        put(b, "%s.%s", external(ref_class(c, ref), buf, sizeof buf), name);
        return true;
    }
    case 0xb4: {
        const char *name, *desc;
        ref_nat(c, u2at(p + 1), &name, &desc);
        if (cause(b, fl, src, 0, detail - 1, true, 0)) put(b, ".");
        put(b, "%s", name);
        return true;
    }
    case 0xb6: case 0xb7: case 0xb8: case 0xb9:
        if (detail == MAX_DETAIL && !inner) put(b, " because the return value of \"");
        put_method(b, c, u2at(p + 1));
        return true;
    }
    return false;
}

char *npe_message(Method *m, int pc) {
    if (!m->code || pc < 0 || pc >= (int)m->code_len) return 0;
    Class *c = m->cls;
    const uint8_t *p = m->code + pc;
    uint8_t op = *p;
    Buf b = {0};
    put(&b, "");
    int depth;
    static const char *kinds[] = {"int", "long", "float", "double", "object", "byte/boolean", "char", "short"};
    if (op >= 0x2e && op <= 0x35) {
        put(&b, "Cannot load from %s array", kinds[op - 0x2e]);
        depth = 1;
    } else if (op >= 0x4f && op <= 0x56) {
        put(&b, "Cannot store to %s array", kinds[op - 0x4f]);
        depth = op == 0x50 || op == 0x52 ? 3 : 2;
    } else if (op == 0xbe) {
        put(&b, "Cannot read the array length");
        depth = 0;
    } else if (op == 0xbf) {
        put(&b, "Cannot throw exception");
        depth = 0;
    } else if (op == 0xc2 || op == 0xc3) {
        put(&b, "Cannot %s synchronized block", op == 0xc2 ? "enter" : "exit");
        depth = 0;
    } else if (op == 0xb4 || op == 0xb5) {
        const char *name, *desc;
        ref_nat(c, u2at(p + 1), &name, &desc);
        put(&b, "Cannot %s field \"%s\"", op == 0xb4 ? "read" : "assign", name);
        depth = op == 0xb4 ? 0 : desc_size(desc);
    } else if (op == 0xb6 || op == 0xb7 || op == 0xb9) {
        const char *name, *desc;
        ref_nat(c, u2at(p + 1), &name, &desc);
        put(&b, "Cannot invoke \"");
        put_method(&b, c, u2at(p + 1));
        put(&b, "\"");
        depth = slot_count(desc);
    } else {
        free(b.s);
        return 0;
    }
    Flow fl = {.m = m};
    analyse(&fl);
    size_t before = b.len;
    if (cause(&b, &fl, pc, depth, MAX_DETAIL, false, " because \"")) {
        put(&b, "\" is null");
    } else {
        b.len = before;
        b.s[before] = 0;
    }
    flow_free(&fl);
    return b.s;
}
