// Compiled programs: `prolog -c prog.pl -o prog` writes the program's
// compiled clauses (bytecode) as an image behind a "#!/usr/bin/prolog -x"
// line, so the kernel runs it like any other program.
#include "pl.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void pred_wipe(Pred *p);
extern Block *main_goal;
Block **saved_inits; // initialization/1 goals kept for the image
size_t nsaved_inits;

// operand layout per instruction (as in compile.c): which words hold atoms or functors
enum { OPK_NONE, OPK_FUNCTOR_B, OPK_CONST_NEXT };
static int op_kind(unsigned op) {
    switch (op) {
    case 4:  // get_struct
    case 14: // put_struct
    case 16: // builtin
        return OPK_FUNCTOR_B;
    case 2:  // get_const
    case 7:  // unify_const
    case 12: // put_const
    case 21: // eval_const
        return OPK_CONST_NEXT;
    }
    return OPK_NONE;
}

// --- writing ---
typedef struct {
    Buf b;
} Out;
static void w64(Out *o, uint64_t v) { buf_add(&o->b, (const char *)&v, 8); }
static void wblock(Out *o, const Block *b) {
    w64(o, b->n);
    w64(o, b->root);
    for (size_t i = 1; i < b->n; i++) w64(o, b->cells[i]);
}

bool save_image(const char *path) {
    Out o = {0};
    buf_adds(&o.b, "#!/usr/bin/prolog -x\n");
    // pad to 8 bytes
    while (o.b.len % 8) buf_addc(&o.b, '\n');
    buf_add(&o.b, "EXSPLIMG", 8);
    w64(&o, 1); // version
    w64(&o, natoms);
    for (size_t i = 0; i < natoms; i++) {
        w64(&o, atoms[i].len);
        buf_add(&o.b, atoms[i].name, atoms[i].len);
        while (o.b.len % 8) buf_addc(&o.b, 0);
    }
    w64(&o, nfunctors);
    for (size_t i = 0; i < nfunctors; i++) w64(&o, ((uint64_t)functors[i].atom << 32) | functors[i].arity);
    w64(&o, nops);
    for (size_t i = 0; i < nops; i++) {
        Op *p = &ops[i];
        w64(&o, p->atom);
        w64(&o, ((uint64_t)p->pre << 32) | (uint32_t)p->pre_type);
        w64(&o, ((uint64_t)p->in << 32) | (uint32_t)p->in_type);
        w64(&o, ((uint64_t)p->post << 32) | (uint32_t)p->post_type);
    }
    w64(&o, (uint64_t)flag_double_quotes);
    w64(&o, (uint64_t)flag_unknown_error);
    // user predicates
    size_t np = 0;
    for (size_t f = 0; f < nfunctors; f++) {
        Pred *p = functors[f].pred;
        if (p && p->kind == P_USER && !p->lib) np++;
    }
    w64(&o, np);
    for (size_t f = 0; f < nfunctors; f++) {
        Pred *p = functors[f].pred;
        if (!p || p->kind != P_USER || p->lib) continue;
        w64(&o, f);
        w64(&o, p->dynamic);
        size_t nc = 0;
        for (Clause *c = p->first; c; c = c->next)
            if (!c->died) nc++;
        w64(&o, nc);
        for (Clause *c = p->first; c; c = c->next) {
            if (c->died) continue;
            w64(&o, c->nregs);
            w64(&o, c->key);
            w64(&o, c->ncode);
            for (size_t i = 0; i < c->ncode; i++) w64(&o, c->code[i]);
            w64(&o, c->npool);
            for (size_t i = 0; i < c->npool; i++) wblock(&o, c->pool[i]);
            wblock(&o, c->src);
        }
    }
    w64(&o, main_goal ? 1 : 0);
    if (main_goal) wblock(&o, main_goal);
    w64(&o, nsaved_inits);
    for (size_t i = 0; i < nsaved_inits; i++) wblock(&o, saved_inits[i]);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) {
        free(o.b.s);
        return false;
    }
    size_t off = 0;
    while (off < o.b.len) {
        ssize_t n = write(fd, o.b.s + off, o.b.len - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
    close(fd);
    chmod(path, 0755);
    free(o.b.s);
    return off == o.b.len;
}

// --- loading ---
typedef struct {
    const uint8_t *p, *end;
    bool bad;
} In;
static uint64_t r64(In *in) {
    if (in->p + 8 > in->end) {
        in->bad = true;
        return 0;
    }
    uint64_t v;
    memcpy(&v, in->p, 8);
    in->p += 8;
    return v;
}

static uint32_t *amap, *fmap;
static size_t namap, nfmap;

static term remap(term t) {
    switch (TAG(t)) {
    case TAG_ATM: return VAL(t) < namap ? MK(TAG_ATM, amap[VAL(t)]) : t;
    case TAG_FUN: return VAL(t) < nfmap ? MK(TAG_FUN, fmap[VAL(t)]) : t;
    }
    return t;
}

static Block *rblock(In *in) {
    size_t n = (size_t)r64(in);
    if (in->bad || n > (size_t)(in->end - in->p) / 8 + 1) {
        in->bad = true;
        return NULL;
    }
    Block *b = malloc(sizeof(Block) + (n ? n : 1) * sizeof(term));
    b->n = n;
    b->root = remap(r64(in));
    b->cells[0] = b->root;
    for (size_t i = 1; i < n;) {
        term c = r64(in);
        if (TAG(c) == TAG_HDR) {
            size_t sz = HDR_SIZE(c);
            b->cells[i++] = c;
            for (size_t k = 0; k < sz && i < n; k++) b->cells[i++] = r64(in);
            continue;
        }
        b->cells[i++] = remap(c);
    }
    return b;
}

bool load_image(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        return false;
    }
    uint8_t *data = malloc((size_t)st.st_size + 8);
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t n = read(fd, data + got, (size_t)st.st_size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    // skip the #! line and padding
    size_t off = 0;
    while (off < got && data[off] != '\n') off++;
    while (off < got && data[off] == '\n') off++;
    if (off + 8 > got || memcmp(data + off, "EXSPLIMG", 8)) {
        free(data);
        fprintf(stderr, "prolog: %s is not a compiled Prolog program\n", path);
        exit(2);
    }
    In in = {data + off + 8, data + got, false};
    if (r64(&in) != 1) fatal("compiled program from another version: compile it again");
    namap = (size_t)r64(&in);
    amap = malloc((namap + 1) * sizeof(uint32_t));
    for (size_t i = 0; i < namap && !in.bad; i++) {
        size_t len = (size_t)r64(&in);
        if (in.p + len > in.end) {
            in.bad = true;
            break;
        }
        amap[i] = intern((const char *)in.p, len);
        in.p += (len + 7) & ~(size_t)7;
    }
    nfmap = (size_t)r64(&in);
    fmap = malloc((nfmap + 1) * sizeof(uint32_t));
    for (size_t i = 0; i < nfmap && !in.bad; i++) {
        uint64_t v = r64(&in);
        uint32_t a = (uint32_t)(v >> 32);
        fmap[i] = functor_of(a < namap ? amap[a] : a, (uint32_t)v);
    }
    size_t nop = (size_t)r64(&in);
    for (size_t i = 0; i < nop && !in.bad; i++) {
        uint32_t a = amap[r64(&in) % (namap ? namap : 1)];
        for (int k = 0; k < 3; k++) {
            uint64_t v = r64(&in);
            if (v >> 32) op_add((int)(v >> 32), (int)(uint32_t)v, a);
        }
    }
    flag_double_quotes = (int)r64(&in);
    flag_unknown_error = (int)r64(&in);
    size_t np = (size_t)r64(&in);
    for (size_t i = 0; i < np && !in.bad; i++) {
        size_t f = (size_t)r64(&in);
        Pred *p = pred_of(f < nfmap ? fmap[f] : 0);
        if (p->kind == P_BUILTIN || p->kind == P_CONTROL) fatal("compiled program redefines a builtin");
        pred_wipe(p);
        p->lib = 0;
        p->kind = P_USER;
        p->dynamic = (uint8_t)r64(&in);
        size_t nc = (size_t)r64(&in);
        for (size_t k = 0; k < nc && !in.bad; k++) {
            Clause *c = calloc(1, sizeof(Clause));
            c->pred = p;
            c->nregs = (uint32_t)r64(&in);
            c->key = remap(r64(&in));
            c->ncode = (size_t)r64(&in);
            if (c->ncode > (size_t)(in.end - in.p) / 8) {
                in.bad = true;
                break;
            }
            c->code = malloc(c->ncode * sizeof(uint64_t));
            for (size_t j = 0; j < c->ncode; j++) c->code[j] = r64(&in);
            // remap atoms and functors in the code
            for (size_t j = 0; j < c->ncode;) {
                uint64_t w = c->code[j++];
                unsigned op = w & 0xff;
                int kind = op_kind(op);
                if (kind == OPK_FUNCTOR_B) {
                    uint32_t b = (uint32_t)(w >> 32);
                    c->code[j - 1] = (w & 0xffffffffu) | ((uint64_t)(b < nfmap ? fmap[b] : b) << 32);
                } else if (kind == OPK_CONST_NEXT && j < c->ncode) {
                    c->code[j] = remap(c->code[j]);
                    j++;
                }
            }
            c->npool = (size_t)r64(&in);
            c->pool = calloc(c->npool + 1, sizeof(Block *));
            for (size_t j = 0; j < c->npool && !in.bad; j++) c->pool[j] = rblock(&in);
            c->src = rblock(&in);
            if (in.bad) break;
            add_clause(c, false);
        }
    }
    if (r64(&in)) main_goal = rblock(&in);
    nsaved_inits = (size_t)r64(&in);
    saved_inits = calloc(nsaved_inits + 1, sizeof(Block *));
    for (size_t i = 0; i < nsaved_inits && !in.bad; i++) saved_inits[i] = rblock(&in);
    free(data);
    if (in.bad) fatal("compiled program is damaged");
    return true;
}
