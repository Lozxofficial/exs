// Making the core objects: ints, floats, strings, tuples, lists, dicts, sets.
#include <stdlib.h>
#include <string.h>

#include "py.h"

Obj *intern_table;

// --- numbers ---

#define SMALL_MIN (-5)
#define SMALL_MAX 1024
static IntObj small_ints[SMALL_MAX - SMALL_MIN + 1];
static int small_ready;

static void init_small(void) {
    for (int i = 0; i <= SMALL_MAX - SMALL_MIN; i++) {
        small_ints[i].h.type = &int_type;
        small_ints[i].v = i + SMALL_MIN;
    }
    small_ready = 1;
}

Obj *new_int(int64_t v) {
    if (v >= SMALL_MIN && v <= SMALL_MAX) {
        if (!small_ready) init_small();
        return (Obj *)&small_ints[v - SMALL_MIN];
    }
    IntObj *o = gc_alloc(&int_type, sizeof(IntObj));
    o->v = v;
    return (Obj *)o;
}

Obj *new_float(double v) {
    FloatObj *o = gc_alloc(&float_type, sizeof(FloatObj));
    o->v = v;
    return (Obj *)o;
}

Obj *bool_of(int b) { return b ? True : False; }

// --- UTF-8 ---

void utf8_encode(uint32_t c, char *out, int *n) {
    if (c < 0x80) {
        out[0] = (char)c;
        *n = 1;
    } else if (c < 0x800) {
        out[0] = (char)(0xc0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3f));
        *n = 2;
    } else if (c < 0x10000) {
        out[0] = (char)(0xe0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3f));
        out[2] = (char)(0x80 | (c & 0x3f));
        *n = 3;
    } else {
        out[0] = (char)(0xf0 | (c >> 18));
        out[1] = (char)(0x80 | ((c >> 12) & 0x3f));
        out[2] = (char)(0x80 | ((c >> 6) & 0x3f));
        out[3] = (char)(0x80 | (c & 0x3f));
        *n = 4;
    }
}

uint32_t utf8_decode(const char *s, int64_t len, int64_t *i) {
    unsigned char c = (unsigned char)s[*i];
    int n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    if (c >= 0x80 && c < 0xc0) n = 1;
    if (*i + n > len) n = 1;
    uint32_t v = n == 1 ? c : n == 2 ? (c & 0x1f) : n == 3 ? (c & 0x0f) : (c & 0x07);
    for (int k = 1; k < n; k++) v = (v << 6) | ((unsigned char)s[*i + k] & 0x3f);
    *i += n;
    return v;
}

int64_t utf8_count(const char *s, int64_t len) {
    int64_t n = 0;
    for (int64_t i = 0; i < len; i++)
        if (((unsigned char)s[i] & 0xc0) != 0x80) n++;
    return n;
}

// --- strings ---

Obj *new_str(const char *s, int64_t len) {
    StrObj *o = gc_alloc(&str_type, sizeof(StrObj) + len + 1);
    if (len) memcpy(o->s, s, len);
    o->s[len] = 0;
    o->len = len;
    o->clen = utf8_count(o->s, len);
    o->hash = -1;
    return (Obj *)o;
}

Obj *new_strz(const char *s) { return new_str(s, (int64_t)strlen(s)); }

Obj *new_strf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < (int)sizeof buf) return new_str(buf, n);
    char *big = xmalloc(n + 1);
    va_start(ap, fmt);
    vsnprintf(big, n + 1, fmt, ap);
    va_end(ap);
    Obj *r = new_str(big, n);
    free(big);
    return r;
}

const char *cstr(Obj *s) { return S(s)->s; }

int64_t str_hash(Obj *o) {
    StrObj *s = S(o);
    if (s->hash != -1) return s->hash;
    uint64_t h = 1469598103934665603ULL;
    for (int64_t i = 0; i < s->len; i++) {
        h ^= (unsigned char)s->s[i];
        h *= 1099511628211ULL;
    }
    int64_t r = (int64_t)(h >> 1);
    if (r == -1) r = -2;
    s->hash = r;
    return r;
}

int str_eq(Obj *a, Obj *b) {
    if (a == b) return 1;
    StrObj *x = S(a), *y = S(b);
    if (x->len != y->len) return 0;
    if (x->hash != -1 && y->hash != -1 && x->hash != y->hash) return 0;
    return !memcmp(x->s, y->s, x->len);
}

int str_eqz(Obj *a, const char *s) {
    size_t n = strlen(s);
    return S(a)->len == (int64_t)n && !memcmp(S(a)->s, s, n);
}

Obj *intern_str(Obj *s) {
    if (!intern_table) {
        intern_table = new_dict();
        gc_root(&intern_table);
    }
    Obj *e = dict_get(intern_table, s);
    if (e) return e;
    dict_set(intern_table, s, s);
    return s;
}

Obj *intern(const char *s) { return intern_str(new_strz(s)); }

Obj *new_bytes(const void *s, int64_t len) {
    BytesObj *o = gc_alloc(&bytes_type, sizeof(BytesObj) + len + 1);
    if (len && s) memcpy(o->s, s, len);
    o->s[len] = 0;
    o->len = len;
    o->hash = -1;
    return (Obj *)o;
}

// --- buffers ---

void buf_add(Buf *b, const char *s, int64_t n) {
    if (b->len + n + 1 > b->cap) {
        int64_t cap = b->cap ? b->cap : 64;
        while (cap < b->len + n + 1) cap *= 2;
        b->s = xrealloc(b->s, cap);
        b->cap = cap;
    }
    if (n) memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}
void buf_adds(Buf *b, const char *s) { buf_add(b, s, (int64_t)strlen(s)); }
void buf_addc(Buf *b, char c) { buf_add(b, &c, 1); }
void buf_addf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < (int)sizeof tmp) {
        buf_add(b, tmp, n);
        return;
    }
    char *big = xmalloc(n + 1);
    va_start(ap, fmt);
    vsnprintf(big, n + 1, fmt, ap);
    va_end(ap);
    buf_add(b, big, n);
    free(big);
}
void buf_addobj(Buf *b, Obj *s) { buf_add(b, S(s)->s, S(s)->len); }
Obj *buf_str(Buf *b) {
    Obj *s = new_str(b->s ? b->s : "", b->len);
    buf_free(b);
    return s;
}
void buf_free(Buf *b) {
    free(b->s);
    b->s = NULL;
    b->len = b->cap = 0;
}

// --- tuples and lists ---

Obj *new_tuple(int64_t n) {
    TupleObj *t = gc_alloc(&tuple_type, sizeof(TupleObj) + n * sizeof(Obj *));
    t->n = n;
    for (int64_t i = 0; i < n; i++) t->items[i] = None;
    return (Obj *)t;
}

Obj *tuple_pack(int n, ...) {
    Obj *t = new_tuple(n);
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) T(t)->items[i] = va_arg(ap, Obj *);
    va_end(ap);
    return t;
}

Obj *new_list(int64_t n) {
    ListObj *l = gc_alloc(&list_type, sizeof(ListObj));
    l->cap = n > 4 ? n : 4;
    l->items = xmalloc(l->cap * sizeof(Obj *));
    l->n = n;
    for (int64_t i = 0; i < n; i++) l->items[i] = None;
    return (Obj *)l;
}

int list_append(Obj *o, Obj *v) {
    ListObj *l = L(o);
    if (l->n == l->cap) {
        l->cap = l->cap * 2 + 4;
        l->items = xrealloc(l->items, l->cap * sizeof(Obj *));
    }
    l->items[l->n++] = v;
    return 0;
}

int list_insert(Obj *o, int64_t i, Obj *v) {
    ListObj *l = L(o);
    if (i < 0) i += l->n;
    if (i < 0) i = 0;
    if (i > l->n) i = l->n;
    list_append(o, v);
    memmove(l->items + i + 1, l->items + i, (l->n - 1 - i) * sizeof(Obj *));
    l->items[i] = v;
    return 0;
}

Obj *tuple_from_list(Obj *l) {
    Obj *t = new_tuple(L(l)->n);
    memcpy(T(t)->items, L(l)->items, L(l)->n * sizeof(Obj *));
    return t;
}

Obj *list_from_iter(Obj *o) {
    if (IS(o, list) || IS(o, tuple)) {
        int64_t n = IS(o, list) ? L(o)->n : T(o)->n;
        Obj *l = new_list(n);
        memcpy(L(l)->items, IS(o, list) ? L(o)->items : T(o)->items, n * sizeof(Obj *));
        return l;
    }
    Obj *it = iter(o);
    if (!it) return NULL;
    Obj *l = new_list(0);
    Obj *v;
    while ((v = next(it))) list_append(l, v);
    if (vm.exc) return NULL;
    return l;
}

Obj *seq_to_tuple(Obj *o) {
    if (IS(o, tuple)) return o;
    Obj *l = list_from_iter(o);
    if (!l) return NULL;
    return tuple_from_list(l);
}

// --- dicts ---

#define D_EMPTY (-1)
#define D_DUMMY (-2)

Obj *new_dict(void) {
    DictObj *d = gc_alloc(&dict_type, sizeof(DictObj));
    return (Obj *)d;
}

static void dict_build_index(DictObj *d, int64_t isize) {
    free(d->ix);
    d->isize = isize;
    d->ix = xmalloc(isize * sizeof(int32_t));
    for (int64_t i = 0; i < isize; i++) d->ix[i] = D_EMPTY;
    uint64_t mask = isize - 1;
    for (int64_t j = 0; j < d->n; j++) {
        if (!d->e[j].k) continue;
        uint64_t h = (uint64_t)d->e[j].h, perturb = h, i = h & mask;
        while (d->ix[i] != D_EMPTY) {
            perturb >>= 5;
            i = (i * 5 + perturb + 1) & mask;
        }
        d->ix[i] = (int32_t)j;
    }
}

static void dict_resize(DictObj *d) {
    // compact the entries, then size the index for the live ones
    int64_t j = 0;
    for (int64_t i = 0; i < d->n; i++)
        if (d->e[i].k) d->e[j++] = d->e[i];
    d->n = j;
    int64_t isize = 8;
    while (isize * 2 / 3 <= d->live * 2 + 1) isize *= 2;
    d->cap = isize * 2 / 3;
    d->e = xrealloc(d->e, d->cap * sizeof(Entry));
    dict_build_index(d, isize);
}

// the entry holding key, or -1 (-2 if comparing raised); *slot is its index slot
static int64_t dict_find(DictObj *d, Obj *key, int64_t h, int64_t *slot) {
    if (!d->ix) {
        *slot = -1;
        return -1;
    }
    uint64_t mask = d->isize - 1, perturb = (uint64_t)h, i = (uint64_t)h & mask;
    int64_t freeslot = -1;
    while (1) {
        int32_t ix = d->ix[i];
        if (ix == D_EMPTY) {
            *slot = freeslot >= 0 ? freeslot : (int64_t)i;
            return -1;
        }
        if (ix == D_DUMMY) {
            if (freeslot < 0) freeslot = (int64_t)i;
        } else {
            Entry *e = &d->e[ix];
            if (e->k == key) {
                *slot = (int64_t)i;
                return ix;
            }
            if (e->h == h) {
                Obj *k = e->k;
                int r;
                if (IS(k, str) && IS(key, str)) r = str_eq(k, key);
                else {
                    r = eq(k, key);
                    if (r < 0) return -2;
                    // the dict changed while comparing
                    if (ix >= d->n || d->e[ix].k != k) return dict_find(d, key, h, slot);
                }
                if (r) {
                    *slot = (int64_t)i;
                    return ix;
                }
            }
        }
        perturb >>= 5;
        i = (i * 5 + perturb + 1) & mask;
    }
}

static int key_hash(Obj *k, int64_t *h) {
    if (IS(k, str)) {
        *h = str_hash(k);
        return 0;
    }
    int err = 0;
    *h = hash(k, &err);
    return err ? -1 : 0;
}

Obj *dict_get(Obj *o, Obj *k) {
    DictObj *d = D(o);
    if (!d->live) return NULL;
    int64_t h, slot;
    if (key_hash(k, &h)) return NULL;
    int64_t ix = dict_find(d, k, h, &slot);
    if (ix < 0) return NULL;
    return d->e[ix].v;
}

Obj *dict_get_str(Obj *d, const char *k) {
    Obj *s = new_strz(k);
    return dict_get(d, s);
}

static int dict_insert(DictObj *d, Obj *k, Obj *v, int64_t h) {
    int64_t slot;
    int64_t ix = dict_find(d, k, h, &slot);
    if (ix == -2) return -1;
    if (ix >= 0) {
        d->e[ix].v = v;
        return 0;
    }
    if (d->n >= d->cap) {
        dict_resize(d);
        dict_find(d, k, h, &slot);
    }
    d->e[d->n] = (Entry){k, v, h};
    d->ix[slot] = (int32_t)d->n;
    d->n++;
    d->live++;
    return 0;
}

int dict_set(Obj *o, Obj *k, Obj *v) {
    int64_t h;
    if (key_hash(k, &h)) return -1;
    return dict_insert(D(o), k, v, h);
}

int dict_set_str(Obj *d, const char *k, Obj *v) { return dict_set(d, intern(k), v); }

int dict_del(Obj *o, Obj *k) {
    DictObj *d = D(o);
    int64_t h, slot;
    if (key_hash(k, &h)) return -1;
    int64_t ix = dict_find(d, k, h, &slot);
    if (ix == -2) return -1;
    if (ix < 0) return 1;
    d->ix[slot] = D_DUMMY;
    d->e[ix].k = d->e[ix].v = NULL;
    d->live--;
    // trailing deleted entries can go
    while (d->n && !d->e[d->n - 1].k) d->n--;
    if (!d->live) {
        d->n = 0;
        for (int64_t i = 0; i < d->isize; i++) d->ix[i] = D_EMPTY;
    }
    return 0;
}

int dict_next(Obj *o, int64_t *pos, Obj **k, Obj **v) {
    DictObj *d = D(o);
    while (*pos < d->n) {
        Entry *e = &d->e[(*pos)++];
        if (e->k) {
            if (k) *k = e->k;
            if (v) *v = e->v;
            return 1;
        }
    }
    return 0;
}

Obj *dict_copy(Obj *o) {
    Obj *n = new_dict();
    int64_t pos = 0;
    Obj *k, *v;
    while (dict_next(o, &pos, &k, &v)) dict_insert(D(n), k, v, D(o)->e[pos - 1].h);
    return n;
}

int dict_update(Obj *d, Obj *other) {
    if (LAYOUT(other) == L_DICT) {
        int64_t pos = 0;
        Obj *k, *v;
        while (dict_next(other, &pos, &k, &v))
            if (dict_insert(D(d), k, v, D(other)->e[pos - 1].h)) return -1;
        return 0;
    }
    // a mapping with keys(), or pairs
    Obj *keys = getattr_opt(other, intern("keys"));
    if (vm.exc) return -1;
    if (keys) {
        Obj *ks = call0(keys);
        if (!ks) return -1;
        Obj *it = iter(ks);
        if (!it) return -1;
        Obj *k;
        while ((k = next(it))) {
            Obj *v = getitem(other, k);
            if (!v || dict_set(d, k, v)) return -1;
        }
        return vm.exc ? -1 : 0;
    }
    Obj *it = iter(other);
    if (!it) return -1;
    Obj *item;
    int64_t i = 0;
    while ((item = next(it))) {
        Obj *pair = seq_to_tuple(item);
        if (!pair) {
            clear_exc();
            return raise_i(TypeError, "cannot convert dictionary update sequence element #%ld to a sequence", (long)i);
        }
        if (T(pair)->n != 2)
            return raise_i(ValueError, "dictionary update sequence element #%ld has length %ld; 2 is required",
                           (long)i, (long)T(pair)->n);
        if (dict_set(d, T(pair)->items[0], T(pair)->items[1])) return -1;
        i++;
    }
    return vm.exc ? -1 : 0;
}

// --- sets: CPython's open addressing, so small ints come out in order ---

static Obj set_dummy_obj;
#define SET_DUMMY (&set_dummy_obj)
#define LINEAR_PROBES 9

Obj *new_set(int frozen) {
    SetObj *s = gc_alloc(frozen ? &frozenset_type : &set_type, sizeof(SetObj));
    s->mask = 7;
    s->t = xcalloc(8, sizeof(Entry));
    s->hash = -1;
    return (Obj *)s;
}

static void set_insert_clean(Entry *t, uint64_t mask, Obj *k, int64_t h) {
    uint64_t perturb = (uint64_t)h, i = (uint64_t)h & mask;
    Entry *e;
    while (1) {
        e = &t[i];
        if (!e->k) goto found;
        if (i + LINEAR_PROBES <= mask) {
            for (int j = 0; j < LINEAR_PROBES; j++) {
                e++;
                if (!e->k) goto found;
            }
        }
        perturb >>= 5;
        i = (i * 5 + 1 + perturb) & mask;
    }
found:
    e->k = k;
    e->h = h;
}

static void set_resize(SetObj *s, int64_t minused) {
    int64_t size = 8;
    while (size <= minused) size <<= 1;
    Entry *old = s->t;
    int64_t oldmask = s->mask;
    s->t = xcalloc(size, sizeof(Entry));
    s->mask = size - 1;
    s->fill = s->used;
    for (int64_t i = 0; i <= oldmask; i++)
        if (old[i].k && old[i].k != SET_DUMMY) set_insert_clean(s->t, s->mask, old[i].k, old[i].h);
    free(old);
}

// 1 found (*where = its entry), 0 not, -1 error; *free_e the first dummy or the empty entry
static int set_find(SetObj *s, Obj *k, int64_t h, Entry **where, Entry **free_e) {
    uint64_t mask = s->mask, perturb = (uint64_t)h, i = (uint64_t)h & mask;
    Entry *freeslot = NULL;
    while (1) {
        Entry *e = &s->t[i];
        int probes = (i + LINEAR_PROBES <= mask) ? LINEAR_PROBES : 0;
        do {
            if (!e->k) {
                *free_e = freeslot ? freeslot : e;
                *where = e;
                return 0;
            }
            if (e->k == SET_DUMMY) {
                if (!freeslot) freeslot = e;
            } else if (e->h == h) {
                if (e->k == k) {
                    *where = e;
                    return 1;
                }
                Obj *start = e->k;
                int r = IS(start, str) && IS(k, str) ? str_eq(start, k) : eq(start, k);
                if (r < 0) return -1;
                if (r) {
                    *where = e;
                    return 1;
                }
            }
            e++;
        } while (probes--);
        perturb >>= 5;
        i = (i * 5 + 1 + perturb) & mask;
    }
}

int set_add(Obj *o, Obj *k) {
    SetObj *s = SET(o);
    int64_t h;
    if (key_hash(k, &h)) return -1;
    Entry *where, *fe;
    int r = set_find(s, k, h, &where, &fe);
    if (r < 0) return -1;
    if (r) return 0;
    int was_empty = !fe->k;
    fe->k = k;
    fe->h = h;
    s->used++;
    if (!was_empty) return 0;
    s->fill++;
    if (s->fill * 5 < s->mask * 3) return 0;
    set_resize(s, s->used > 50000 ? s->used * 2 : s->used * 4);
    return 0;
}

int set_contains(Obj *o, Obj *k) {
    int64_t h;
    if (key_hash(k, &h)) {
        // an unhashable set looks for a frozenset of itself
        if (exc_is(TypeError) && IS(k, set)) {
            clear_exc();
            Obj *f = set_copy(k, 1);
            return set_contains(o, f);
        }
        return -1;
    }
    Entry *where, *fe;
    return set_find(SET(o), k, h, &where, &fe);
}

int set_discard(Obj *o, Obj *k) {
    int64_t h;
    if (key_hash(k, &h)) return -1;
    Entry *where, *fe;
    int r = set_find(SET(o), k, h, &where, &fe);
    if (r <= 0) return r;
    where->k = SET_DUMMY;
    where->h = -1;
    SET(o)->used--;
    return 1;
}

int set_next(Obj *o, int64_t *pos, Obj **k) {
    SetObj *s = SET(o);
    while (*pos <= s->mask) {
        Entry *e = &s->t[(*pos)++];
        if (e->k && e->k != SET_DUMMY) {
            *k = e->k;
            return 1;
        }
    }
    return 0;
}

Obj *set_copy(Obj *o, int frozen) {
    Obj *n = new_set(frozen);
    int64_t pos = 0;
    Obj *k;
    while (set_next(o, &pos, &k)) set_add(n, k);
    return n;
}

// --- other objects ---

Obj *new_cell(Obj *v) {
    CellObj *c = gc_alloc(&cell_type, sizeof(CellObj));
    c->v = v;
    return (Obj *)c;
}

Obj *new_method(Obj *func, Obj *self) {
    MethodObj *m = gc_alloc(&method_type, sizeof(MethodObj));
    m->func = func;
    m->self = self;
    return (Obj *)m;
}

Obj *new_builtin(const char *name, CFunc fn, Obj *self, int method) {
    BuiltinObj *b = gc_alloc(&builtin_type, sizeof(BuiltinObj));
    b->name = name;
    b->fn = fn;
    b->self = self;
    b->method = method;
    return (Obj *)b;
}

Obj *new_module(Obj *name) {
    ModuleObj *m = gc_alloc(&module_type, sizeof(ModuleObj));
    m->name = name;
    m->dict = new_dict();
    dict_set_str(m->dict, "__name__", name);
    dict_set_str(m->dict, "__doc__", None);
    return (Obj *)m;
}

Obj *new_instance(Type *t) {
    InstanceObj *o = gc_alloc(t, sizeof(InstanceObj));
    o->dict = new_dict();
    return (Obj *)o;
}

Obj *new_range(int64_t a, int64_t b, int64_t c) {
    RangeObj *r = gc_alloc(&range_type, sizeof(RangeObj));
    r->start = a;
    r->stop = b;
    r->step = c;
    return (Obj *)r;
}

Obj *new_slice(Obj *a, Obj *b, Obj *c) {
    SliceObj *s = gc_alloc(&slice_type, sizeof(SliceObj));
    s->start = a;
    s->stop = b;
    s->step = c;
    return (Obj *)s;
}

Obj *new_iter(int kind, Obj *src) {
    IterObj *it = gc_alloc(&iter_type, sizeof(IterObj));
    it->kind = kind;
    it->src = src;
    return (Obj *)it;
}
