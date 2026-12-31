// Atoms, functors, the heap, unification, standard order, errors.
#include "pl.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <unistd.h>

Atom *atoms;
size_t natoms, atoms_cap;
static int32_t *atom_hash;
static size_t atom_hash_size;
Functor *functors;
size_t nfunctors, functors_cap;
static int32_t *fun_hash;
static size_t fun_hash_size;

term *H;
size_t Htop, Hcap, HB;

void fatal(const char *msg) {
    fprintf(stderr, "prolog: %s\n", msg);
    exit(2);
}

static void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) fatal("out of memory");
    return q;
}

static uint32_t hash_bytes(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

static void atom_rehash(void) {
    atom_hash_size = atom_hash_size ? atom_hash_size * 2 : 4096;
    atom_hash = xrealloc(atom_hash, atom_hash_size * sizeof(int32_t));
    for (size_t i = 0; i < atom_hash_size; i++) atom_hash[i] = -1;
    for (size_t i = 0; i < natoms; i++) {
        size_t b = atoms[i].hash & (atom_hash_size - 1);
        atoms[i].next = atom_hash[b];
        atom_hash[b] = (int32_t)i;
    }
}

uint32_t intern(const char *s, size_t len) {
    uint32_t h = hash_bytes(s, len);
    if (atom_hash_size) {
        for (int32_t i = atom_hash[h & (atom_hash_size - 1)]; i >= 0; i = atoms[i].next)
            if (atoms[i].hash == h && atoms[i].len == len && !memcmp(atoms[i].name, s, len)) return (uint32_t)i;
    }
    if (natoms == atoms_cap) {
        atoms_cap = atoms_cap ? atoms_cap * 2 : 2048;
        atoms = xrealloc(atoms, atoms_cap * sizeof(Atom));
    }
    Atom *a = &atoms[natoms];
    a->name = xrealloc(NULL, len + 1);
    memcpy(a->name, s, len);
    a->name[len] = 0;
    a->len = (uint32_t)len;
    a->hash = h;
    a->ops = 0;
    natoms++;
    if (natoms * 2 > atom_hash_size) atom_rehash();
    else {
        size_t b = h & (atom_hash_size - 1);
        a->next = atom_hash[b];
        atom_hash[b] = (int32_t)(natoms - 1);
    }
    return (uint32_t)(natoms - 1);
}

uint32_t intern_z(const char *s) { return intern(s, strlen(s)); }

static void fun_rehash(void) {
    fun_hash_size = fun_hash_size ? fun_hash_size * 2 : 4096;
    fun_hash = xrealloc(fun_hash, fun_hash_size * sizeof(int32_t));
    for (size_t i = 0; i < fun_hash_size; i++) fun_hash[i] = -1;
    for (size_t i = 0; i < nfunctors; i++) {
        size_t b = (functors[i].atom * 31u + functors[i].arity) & (fun_hash_size - 1);
        functors[i].next = fun_hash[b];
        fun_hash[b] = (int32_t)i;
    }
}

uint32_t functor_of(uint32_t atom, uint32_t arity) {
    if (fun_hash_size) {
        size_t b = (atom * 31u + arity) & (fun_hash_size - 1);
        for (int32_t i = fun_hash[b]; i >= 0; i = functors[i].next)
            if (functors[i].atom == atom && functors[i].arity == arity) return (uint32_t)i;
    }
    if (nfunctors == functors_cap) {
        functors_cap = functors_cap ? functors_cap * 2 : 2048;
        functors = xrealloc(functors, functors_cap * sizeof(Functor));
    }
    Functor *f = &functors[nfunctors++];
    f->atom = atom;
    f->arity = arity;
    f->pred = NULL;
    if (nfunctors * 2 > fun_hash_size) fun_rehash();
    else {
        size_t b = (atom * 31u + arity) & (fun_hash_size - 1);
        f->next = fun_hash[b];
        fun_hash[b] = (int32_t)(nfunctors - 1);
    }
    return (uint32_t)(nfunctors - 1);
}

// --- the heap ---

#define HEAP_MAX ((size_t)1 << 31) // cells: 16 GB, a sanity limit

size_t heap_alloc(size_t n) {
    if (Htop + n > Hcap) {
        size_t c = Hcap ? Hcap : 1 << 16;
        while (Htop + n > c) c *= 2;
        if (c > HEAP_MAX) resource_error("memory");
        term *nh = realloc(H, c * sizeof(term));
        if (!nh) resource_error("memory");
        H = nh;
        Hcap = c;
    }
    size_t i = Htop;
    Htop += n;
    return i;
}

term new_var(void) {
    size_t i = heap_alloc(1);
    H[i] = MK(TAG_REF, i);
    return H[i];
}

term deref(term t) {
    while (TAG(t) == TAG_REF) {
        term v = H[VAL(t)];
        if (v == t) return t;
        t = v;
    }
    return t;
}

TrailEnt *TR;
size_t TRtop, TRcap;

void trail_push(size_t idx, term old) {
    if (TRtop == TRcap) {
        TRcap = TRcap ? TRcap * 2 : 1 << 14;
        TR = realloc(TR, TRcap * sizeof(TrailEnt));
        if (!TR) fatal("out of memory (trail)");
    }
    TR[TRtop].idx = idx;
    TR[TRtop].old = old;
    TRtop++;
}

void bind(size_t idx, term val) {
    if (idx < HB) trail_push(idx, H[idx]);
    H[idx] = val;
}

// destructive assignment that backtracking undoes (setarg/3)
void bind_always(size_t idx, term val) {
    trail_push(idx, H[idx]);
    H[idx] = val;
}

term make_struct(uint32_t f, const term *args) {
    size_t n = functors[f].arity;
    if (n == 0) return MK(TAG_ATM, functors[f].atom);
    size_t i = heap_alloc(n + 1);
    H[i] = MK(TAG_FUN, f);
    for (size_t k = 0; k < n; k++) H[i + 1 + k] = args ? args[k] : MK(TAG_REF, i + 1 + k);
    return MK(TAG_STR, i);
}

static term make_box(int kind, const void *data, size_t bytes) {
    size_t n = (bytes + 7) / 8;
    size_t i = heap_alloc(n + 1);
    H[i] = HDR(kind, n);
    if (n) H[i + n] = 0;
    memcpy(&H[i + 1], data, bytes);
    return MK(TAG_BOX, i);
}

term make_int(sint v) {
    if (v >= SMALL_MIN && v <= SMALL_MAX) return MKINT(v);
    // a 64-bit int that doesn't fit the tag: a one-limb-pair "big" box
    // layout of BOX_BIG: cell 0 = sign (0/1) | nlimbs << 1, then 32-bit limbs packed two per cell
    uint64_t mag = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    uint64_t cells[2];
    cells[0] = (v < 0 ? 1 : 0) | (2u << 1);
    cells[1] = mag;
    return make_box(BOX_BIG, cells, sizeof(cells));
}

term make_float(double d) { return make_box(BOX_FLT, &d, sizeof d); }

term make_string(const char *s, size_t n) {
    size_t cells = (n + 8) / 8 + 1;
    size_t i = heap_alloc(cells + 1);
    H[i] = HDR(BOX_STRG, cells);
    H[i + 1] = n;
    H[i + cells] = 0;
    memcpy(&H[i + 2], s, n);
    ((char *)&H[i + 2])[n] = 0;
    return MK(TAG_BOX, i);
}

static int box_kind(term t) { return TAG(t) == TAG_BOX ? HDR_KIND(H[VAL(t)]) : 0; }
bool is_int(term t) { return TAG(t) == TAG_INT || box_kind(t) == BOX_BIG; }
bool is_big(term t) { return box_kind(t) == BOX_BIG; }
bool is_float(term t) { return box_kind(t) == BOX_FLT; }
bool is_string(term t) { return box_kind(t) == BOX_STRG; }
bool is_number(term t) { return TAG(t) == TAG_INT || box_kind(t) == BOX_FLT || box_kind(t) == BOX_BIG; }
bool is_atomic(term t) { return TAG(t) == TAG_ATM || TAG(t) == TAG_INT || TAG(t) == TAG_BOX; }
bool is_callable(term t) { return TAG(t) == TAG_ATM || TAG(t) == TAG_STR; }

double get_float(term t) {
    double d;
    memcpy(&d, &H[VAL(t) + 1], sizeof d);
    return d;
}

const char *string_data(term t, size_t *len) {
    size_t i = VAL(t);
    if (len) *len = H[i + 1];
    return (const char *)&H[i + 2];
}

// big integers: sign + 32-bit limbs, little-endian, packed two per cell
const uint32_t *big_limbs(term t, size_t *n, bool *neg) {
    size_t i = VAL(t);
    *neg = H[i + 1] & 1;
    *n = (size_t)(H[i + 1] >> 1);
    return (const uint32_t *)&H[i + 2];
}

term make_big(bool neg, const uint32_t *limbs, size_t n) {
    while (n && !limbs[n - 1]) n--;
    if (n <= 2) {
        uint64_t m = n ? limbs[0] : 0;
        if (n == 2) m |= (uint64_t)limbs[1] << 32;
        if (!neg && m <= (uint64_t)INT64_MAX) return make_int((sint)m);
        if (neg && m <= (uint64_t)INT64_MAX + 1) return make_int((sint)(0 - m));
    }
    size_t cells = 1 + (n + 1) / 2;
    size_t i = heap_alloc(cells + 1);
    H[i] = HDR(BOX_BIG, cells);
    H[i + cells] = 0;
    H[i + 1] = (neg ? 1 : 0) | ((uint64_t)n << 1);
    memcpy(&H[i + 2], limbs, n * 4);
    return MK(TAG_BOX, i);
}

bool get_int(term t, sint *out) {
    if (TAG(t) == TAG_INT) {
        *out = INTVAL(t);
        return true;
    }
    if (is_big(t)) {
        size_t n;
        bool neg;
        const uint32_t *l = big_limbs(t, &n, &neg);
        if (n > 2) return false;
        uint64_t m = (n > 0 ? l[0] : 0) | (n > 1 ? (uint64_t)l[1] << 32 : 0);
        if (!neg && m > (uint64_t)INT64_MAX) return false;
        if (neg && m > (uint64_t)INT64_MAX + 1) return false;
        *out = neg ? (sint)(0 - m) : (sint)m;
        return true;
    }
    return false;
}

uint32_t term_functor(term t) {
    if (TAG(t) == TAG_ATM) return functor_of((uint32_t)VAL(t), 0);
    return (uint32_t)VAL(H[VAL(t)]);
}

size_t arity_of(term t) { return TAG(t) == TAG_STR ? functors[VAL(H[VAL(t)])].arity : 0; }
term arg(term t, size_t i) { return H[VAL(t) + i]; }

term make_list(const term *items, size_t n, term tail) {
    if (!n) return tail;
    size_t i = heap_alloc(3 * n);
    for (size_t k = 0; k < n; k++) {
        H[i + 3 * k] = MK(TAG_FUN, f_dot);
        H[i + 3 * k + 1] = items ? items[k] : MK(TAG_REF, i + 3 * k + 1);
        H[i + 3 * k + 2] = k + 1 < n ? MK(TAG_STR, i + 3 * (k + 1)) : tail;
    }
    return MK(TAG_STR, i);
}

static int utf8_decode(const char *s, size_t n, size_t *pos) {
    const uint8_t *p = (const uint8_t *)s + *pos;
    size_t left = n - *pos;
    int c = p[0];
    if (c < 0x80 || left < 2) {
        (*pos)++;
        return c;
    }
    if ((c & 0xe0) == 0xc0) {
        *pos += 2;
        return ((c & 0x1f) << 6) | (p[1] & 0x3f);
    }
    if ((c & 0xf0) == 0xe0 && left >= 3) {
        *pos += 3;
        return ((c & 0x0f) << 12) | ((p[1] & 0x3f) << 6) | (p[2] & 0x3f);
    }
    if ((c & 0xf8) == 0xf0 && left >= 4) {
        *pos += 4;
        return ((c & 0x07) << 18) | ((p[1] & 0x3f) << 12) | ((p[2] & 0x3f) << 6) | (p[3] & 0x3f);
    }
    (*pos)++;
    return c;
}

void utf8_add(Buf *b, int c) {
    if (c < 0x80) buf_addc(b, c);
    else if (c < 0x800) {
        buf_addc(b, 0xc0 | (c >> 6));
        buf_addc(b, 0x80 | (c & 0x3f));
    } else if (c < 0x10000) {
        buf_addc(b, 0xe0 | (c >> 12));
        buf_addc(b, 0x80 | ((c >> 6) & 0x3f));
        buf_addc(b, 0x80 | (c & 0x3f));
    } else {
        buf_addc(b, 0xf0 | (c >> 18));
        buf_addc(b, 0x80 | ((c >> 12) & 0x3f));
        buf_addc(b, 0x80 | ((c >> 6) & 0x3f));
        buf_addc(b, 0x80 | (c & 0x3f));
    }
}

// a list of the characters of s (UTF-8): codes, or one-char atoms
term list_from_codes(const char *s, size_t n, bool chars) {
    size_t count = 0;
    for (size_t p = 0; p < n; count++) utf8_decode(s, n, &p);
    if (!count) return a_nil;
    size_t base = heap_alloc(3 * count);
    size_t p = 0;
    for (size_t k = 0; k < count; k++) {
        size_t start = p;
        int c = utf8_decode(s, n, &p);
        H[base + 3 * k] = MK(TAG_FUN, f_dot);
        H[base + 3 * k + 1] = chars ? MK(TAG_ATM, intern(s + start, p - start)) : MKINT(c);
        H[base + 3 * k + 2] = k + 1 < count ? MK(TAG_STR, base + 3 * (k + 1)) : a_nil;
    }
    return MK(TAG_STR, base);
}

// --- unification ---

static term *ustack;
static size_t ucap;

static void upush(size_t *sp, term a, term b) {
    if (*sp + 2 > ucap) {
        ucap = ucap ? ucap * 2 : 1024;
        ustack = realloc(ustack, ucap * sizeof(term));
        if (!ustack) fatal("out of memory");
    }
    ustack[(*sp)++] = a;
    ustack[(*sp)++] = b;
}

static bool box_equal(term a, term b) {
    size_t i = VAL(a), j = VAL(b);
    if (H[i] != H[j]) return false;
    return !memcmp(&H[i + 1], &H[j + 1], HDR_SIZE(H[i]) * 8);
}

bool occurs_in(size_t v, term t);

bool unify(term a, term b) {
    size_t sp = 0, base = 0;
    upush(&sp, a, b);
    while (sp > base) {
        b = deref(ustack[--sp]);
        a = deref(ustack[--sp]);
        if (a == b) continue;
        if (TAG(a) == TAG_REF) {
            if (TAG(b) == TAG_REF && VAL(b) > VAL(a)) bind(VAL(b), a);
            else {
                if (flag_occurs_check && occurs_in(VAL(a), b)) return false;
                bind(VAL(a), b);
            }
            continue;
        }
        if (TAG(b) == TAG_REF) {
            if (flag_occurs_check && occurs_in(VAL(b), a)) return false;
            bind(VAL(b), a);
            continue;
        }
        if (TAG(a) != TAG(b)) return false;
        switch (TAG(a)) {
        case TAG_STR: {
            size_t i = VAL(a), j = VAL(b);
            if (H[i] != H[j]) return false;
            size_t n = functors[VAL(H[i])].arity;
            for (size_t k = n; k >= 1; k--) upush(&sp, H[i + k], H[j + k]);
            break;
        }
        case TAG_BOX:
            if (!box_equal(a, b)) return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

bool occurs_in(size_t v, term t) {
    t = deref(t);
    for (;;) {
        if (TAG(t) == TAG_REF) return VAL(t) == v;
        if (TAG(t) != TAG_STR) return false;
        size_t i = VAL(t), n = functors[VAL(H[i])].arity;
        for (size_t k = 1; k < n; k++)
            if (occurs_in(v, H[i + k])) return true;
        t = deref(H[i + n]);
    }
}

// --- standard order: Var < Number < Atom < String < Compound ---

static int type_rank(term t) {
    switch (TAG(t)) {
    case TAG_REF: return 0;
    case TAG_INT: return 1;
    case TAG_ATM: return 3;
    case TAG_STR: return 5;
    case TAG_BOX: return HDR_KIND(H[VAL(t)]) == BOX_STRG ? 4 : 1;
    }
    return 6;
}

int compare_numbers(term a, term b); // arith.c: standard order of two numbers

static int cmp_text(const char *a, size_t na, const char *b, size_t nb) {
    int c = memcmp(a, b, na < nb ? na : nb);
    if (c) return c < 0 ? -1 : 1;
    return na < nb ? -1 : na > nb;
}

int compare_terms(term a, term b) {
    for (;;) {
        a = deref(a);
        b = deref(b);
        if (a == b) return 0;
        int ra = type_rank(a), rb = type_rank(b);
        if (ra != rb) return ra < rb ? -1 : 1;
        switch (ra) {
        case 0: return VAL(a) < VAL(b) ? -1 : 1;
        case 1: return compare_numbers(a, b);
        case 3: return cmp_text(atoms[VAL(a)].name, atoms[VAL(a)].len, atoms[VAL(b)].name, atoms[VAL(b)].len);
        case 4: {
            size_t na, nb;
            const char *sa = string_data(a, &na), *sb = string_data(b, &nb);
            return cmp_text(sa, na, sb, nb);
        }
        default: {
            Functor *fa = &functors[VAL(H[VAL(a)])], *fb = &functors[VAL(H[VAL(b)])];
            if (fa->arity != fb->arity) return fa->arity < fb->arity ? -1 : 1;
            if (fa->atom != fb->atom) {
                Atom *x = &atoms[fa->atom], *y = &atoms[fb->atom];
                return cmp_text(x->name, x->len, y->name, y->len);
            }
            size_t i = VAL(a), j = VAL(b);
            for (size_t k = 1; k < fa->arity; k++) {
                int c = compare_terms(H[i + k], H[j + k]);
                if (c) return c;
            }
            a = H[i + fa->arity];
            b = H[j + fa->arity];
        }
        }
    }
}

// --- blocks: a term copied off the heap, cells relative to the block ---

typedef struct {
    size_t from, to;
} VMap;

Block *block_of(term t) {
    // two passes would be cleaner; one pass with a growable cell array and
    // a map from heap variables to block cells
    size_t cap = 64, n = 0;
    term *cells = malloc(cap * sizeof(term));
    VMap *vm = NULL;
    size_t nvm = 0, vmcap = 0;
    // work list: (block cell to fill, heap term)
    typedef struct {
        size_t slot;
        term t;
    } Work;
    Work *wl = NULL;
    size_t nwl = 0, wlcap = 0;
#define NEED(k)                                                                                                       \
    do {                                                                                                              \
        while (n + (k) > cap) cap *= 2;                                                                               \
        cells = realloc(cells, cap * sizeof(term));                                                                   \
        if (!cells) fatal("out of memory");                                                                           \
    } while (0)
#define PUSHW(s, tt)                                                                                                  \
    do {                                                                                                              \
        if (nwl == wlcap) {                                                                                           \
            wlcap = wlcap ? wlcap * 2 : 64;                                                                           \
            wl = realloc(wl, wlcap * sizeof(Work));                                                                   \
        }                                                                                                             \
        wl[nwl].slot = (s);                                                                                           \
        wl[nwl].t = (tt);                                                                                             \
        nwl++;                                                                                                        \
    } while (0)
    NEED(1);
    n = 1; // cell 0 holds the root
    PUSHW(0, t);
    while (nwl) {
        Work w = wl[--nwl];
        term x = deref(w.t);
        switch (TAG(x)) {
        case TAG_REF: {
            size_t k;
            for (k = 0; k < nvm; k++)
                if (vm[k].from == VAL(x)) break;
            if (k == nvm) {
                if (nvm == vmcap) {
                    vmcap = vmcap ? vmcap * 2 : 16;
                    vm = realloc(vm, vmcap * sizeof(VMap));
                }
                NEED(1);
                vm[nvm].from = VAL(x);
                vm[nvm].to = n;
                cells[n] = MK(TAG_REF, n);
                n++;
                nvm++;
            }
            cells[w.slot] = MK(TAG_REF, vm[k].to);
            break;
        }
        case TAG_STR: {
            size_t i = VAL(x), ar = functors[VAL(H[i])].arity;
            NEED(ar + 1);
            size_t at = n;
            n += ar + 1;
            cells[at] = H[i];
            for (size_t k = 0; k < ar; k++) PUSHW(at + 1 + k, H[i + 1 + k]);
            cells[w.slot] = MK(TAG_STR, at);
            break;
        }
        case TAG_BOX: {
            size_t i = VAL(x), sz = HDR_SIZE(H[i]);
            NEED(sz + 1);
            memcpy(&cells[n], &H[i], (sz + 1) * sizeof(term));
            cells[w.slot] = MK(TAG_BOX, n);
            n += sz + 1;
            break;
        }
        default:
            cells[w.slot] = x;
        }
    }
    free(wl);
    free(vm);
    Block *b = malloc(sizeof(Block) + n * sizeof(term));
    if (!b) fatal("out of memory");
    b->n = n;
    memcpy(b->cells, cells, n * sizeof(term));
    b->root = cells[0];
    free(cells);
    return b;
#undef NEED
#undef PUSHW
}

term block_to_heap(const Block *b) {
    if (b->n <= 1) return b->root;
    size_t base = heap_alloc(b->n - 1) - 1; // cell 0 isn't copied
    size_t i = 1;
    while (i < b->n) {
        term c = b->cells[i];
        switch (TAG(c)) {
        case TAG_REF:
        case TAG_STR:
        case TAG_BOX: H[base + i] = MK(TAG(c), VAL(c) + base); i++; break;
        case TAG_HDR: {
            size_t sz = HDR_SIZE(c);
            memcpy(&H[base + i], &b->cells[i], (sz + 1) * sizeof(term));
            i += sz + 1;
            break;
        }
        default: H[base + i] = c; i++;
        }
    }
    term r = b->root;
    if (TAG(r) == TAG_REF || TAG(r) == TAG_STR || TAG(r) == TAG_BOX) r = MK(TAG(r), VAL(r) + base);
    return r;
}

// --- buffers ---

void buf_add(Buf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 64;
        while (b->len + n + 1 > c) c *= 2;
        b->s = xrealloc(b->s, c);
        b->cap = c;
    }
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}
void buf_addc(Buf *b, int c) {
    char ch = (char)c;
    buf_add(b, &ch, 1);
}
void buf_adds(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_printf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) {
        buf_add(b, tmp, (size_t)n);
        return;
    }
    char *big = malloc((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    buf_add(b, big, (size_t)n);
    free(big);
}

// the text of an atom, string, number, or code/char list
bool text_of(term t, Buf *b) {
    t = deref(t);
    switch (TAG(t)) {
    case TAG_ATM: buf_add(b, atoms[VAL(t)].name, atoms[VAL(t)].len); return true;
    case TAG_INT: format_int(b, INTVAL(t)); return true;
    case TAG_BOX:
        if (is_string(t)) {
            size_t n;
            const char *s = string_data(t, &n);
            buf_add(b, s, n);
        } else {
            Buf tmp = {0};
            write_term(&tmp, t, 0, 0);
            buf_add(b, tmp.s, tmp.len);
            free(tmp.s);
        }
        return true;
    case TAG_STR: {
        size_t start = b->len;
        while (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_dot) {
            term c = deref(H[VAL(t) + 1]);
            if (TAG(c) == TAG_INT && INTVAL(c) >= 0 && INTVAL(c) <= 0x10ffff) utf8_add(b, (int)INTVAL(c));
            else if (TAG(c) == TAG_ATM) {
                Atom *a = &atoms[VAL(c)];
                size_t p = 0;
                if (!a->len) goto bad;
                utf8_decode(a->name, a->len, &p);
                if (p != a->len) goto bad;
                buf_add(b, a->name, a->len);
            } else
                goto bad;
            t = deref(H[VAL(t) + 2]);
        }
        if (t == a_nil) return true;
    bad:
        b->len = start;
        if (b->s) b->s[start] = 0;
        return false;
    }
    }
    return false;
}

// --- errors ---

uint32_t cur_bi_fun = UINT32_MAX;

static term err_ctx(void) {
    if (cur_bi_fun == UINT32_MAX) return new_var();
    // library helpers like '$arg'/3 report as the predicate the program called (arg/3)
    const char *n = atoms[functors[cur_bi_fun].atom].name;
    term name = n[0] == '$' && n[1] ? ATOM(n + 1) : MK(TAG_ATM, functors[cur_bi_fun].atom);
    term pi[2] = {name, MKINT(functors[cur_bi_fun].arity)};
    term c[2] = {make_struct(f_slash, pi), new_var()};
    return make_struct(functor_of(intern_z("context"), 2), c);
}

static _Noreturn void throw_error(term formal) {
    term e[2] = {formal, err_ctx()};
    throw_term(make_struct(f_error, e));
}

void inst_error(void) { throw_error(ATOM("instantiation_error")); }
void type_error(const char *type, term culprit) {
    term a[2] = {ATOM(type), culprit};
    throw_error(make_struct(functor_of(intern_z("type_error"), 2), a));
}
void dom_error(const char *dom, term culprit) {
    term a[2] = {ATOM(dom), culprit};
    throw_error(make_struct(functor_of(intern_z("domain_error"), 2), a));
}
void exist_error(const char *kind, term culprit) {
    term a[2] = {ATOM(kind), culprit};
    throw_error(make_struct(functor_of(intern_z("existence_error"), 2), a));
}
void perm_error(const char *action, const char *type, term culprit) {
    term a[3] = {ATOM(action), ATOM(type), culprit};
    throw_error(make_struct(functor_of(intern_z("permission_error"), 3), a));
}
void repr_error(const char *what) {
    term a[1] = {ATOM(what)};
    throw_error(make_struct(functor_of(intern_z("representation_error"), 1), a));
}
void eval_error(const char *what) {
    term a[1] = {ATOM(what)};
    throw_error(make_struct(functor_of(intern_z("evaluation_error"), 1), a));
}
void resource_error(const char *what) {
    term a[1] = {ATOM(what)};
    throw_error(make_struct(functor_of(intern_z("resource_error"), 1), a));
}
void syntax_error(const char *msg) {
    term a[1] = {ATOM(msg)};
    throw_error(make_struct(functor_of(intern_z("syntax_error"), 1), a));
}

// --- common atoms ---
term a_nil, a_true, a_fail, a_dot, a_curly, a_comma, a_semi, a_arrow, a_softarrow, a_neck, a_minus, a_plus, a_eof,
    a_error, a_end_of_file, a_user, a_empty, a_bar, a_call, a_not, a_emptylist;
uint32_t f_dot, f_comma, f_semi, f_arrow, f_softarrow, f_neck1, f_neck2, f_call1, f_error, f_minus2, f_slash, f_eq,
    f_curly, f_var, f_not, f_colon, f_dcg, f_plus2, f_minus1, f_caret, f_stream;

void core_init(void) {
    a_nil = ATOM("[]");
    a_true = ATOM("true");
    a_fail = ATOM("fail");
    a_dot = ATOM(".");
    a_curly = ATOM("{}");
    a_comma = ATOM(",");
    a_semi = ATOM(";");
    a_arrow = ATOM("->");
    a_softarrow = ATOM("*->");
    a_neck = ATOM(":-");
    a_minus = ATOM("-");
    a_plus = ATOM("+");
    a_end_of_file = ATOM("end_of_file");
    a_eof = a_end_of_file;
    a_error = ATOM("error");
    a_user = ATOM("user");
    a_empty = ATOM("");
    a_bar = ATOM("|");
    a_call = ATOM("call");
    a_not = ATOM("\\+");
    a_emptylist = a_nil;
    f_dot = functor_of((uint32_t)VAL(a_dot), 2);
    f_comma = functor_of((uint32_t)VAL(a_comma), 2);
    f_semi = functor_of((uint32_t)VAL(a_semi), 2);
    f_arrow = functor_of((uint32_t)VAL(a_arrow), 2);
    f_softarrow = functor_of((uint32_t)VAL(a_softarrow), 2);
    f_neck1 = functor_of((uint32_t)VAL(a_neck), 1);
    f_neck2 = functor_of((uint32_t)VAL(a_neck), 2);
    f_call1 = functor_of((uint32_t)VAL(a_call), 1);
    f_error = functor_of(intern_z("error"), 2);
    f_minus2 = functor_of((uint32_t)VAL(a_minus), 2);
    f_minus1 = functor_of((uint32_t)VAL(a_minus), 1);
    f_plus2 = functor_of((uint32_t)VAL(a_plus), 2);
    f_slash = functor_of(intern_z("/"), 2);
    f_eq = functor_of(intern_z("="), 2);
    f_curly = functor_of((uint32_t)VAL(a_curly), 1);
    f_var = functor_of(intern_z("$VAR"), 1);
    f_not = functor_of((uint32_t)VAL(a_not), 1);
    f_colon = functor_of(intern_z(":"), 2);
    f_dcg = functor_of(intern_z("-->"), 2);
    f_caret = functor_of(intern_z("^"), 2);
    f_stream = functor_of(intern_z("$stream"), 1);
}
