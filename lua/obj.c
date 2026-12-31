// exs Lua: memory, strings, tables, functions and the garbage collector.
#include "lua.h"

#include <stdlib.h>
#include <string.h>

// --- memory ----------------------------------------------------------------------------------

void *lrealloc(lua_State *L, void *p, size_t old, size_t n) {
    Global *g = L->G;
    if (n == 0) {
        free(p);
        g->totalbytes -= old;
        return NULL;
    }
    void *q = realloc(p, n);
    if (!q) {
        gc_collect(L);
        q = realloc(p, n);
        if (!q) lua_throw(L, ST_ERRMEM);
    }
    g->totalbytes += n - old;
    return q;
}

void *lmalloc(lua_State *L, size_t n) { return lrealloc(L, NULL, 0, n); }
void lfree(lua_State *L, void *p, size_t n) {
    if (p) lrealloc(L, p, n, 0);
}

static GCObj *newobj(lua_State *L, int type, size_t size) {
    GCObj *o = lmalloc(L, size);
    memset(o, 0, size);
    o->gctype = (uint8_t)type;
    o->gcnext = L->G->allgc;
    L->G->allgc = o;
    return o;
}

// --- strings ---------------------------------------------------------------------------------

static uint32_t str_hash(const char *s, size_t len) {
    uint32_t h = 2166136261u ^ (uint32_t)len;
    size_t step = (len >> 6) + 1; // long strings: sample
    for (size_t i = 0; i < len; i += step) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

static void strt_resize(lua_State *L, uint32_t n) {
    Global *g = L->G;
    String **nt = calloc(n, sizeof *nt);
    if (!nt) return; // keep the old (longer chains)
    for (uint32_t i = 0; i < g->strsize; i++) {
        String *s = g->strt[i];
        while (s) {
            String *next = s->hnext;
            uint32_t b = s->hash & (n - 1);
            s->hnext = nt[b];
            nt[b] = s;
            s = next;
        }
    }
    free(g->strt);
    g->strt = nt;
    g->strsize = n;
}

String *str_new(lua_State *L, const char *s, size_t len) {
    Global *g = L->G;
    uint32_t h = str_hash(s, len);
    for (String *x = g->strt[h & (g->strsize - 1)]; x; x = x->hnext)
        if (x->hash == h && x->len == len && memcmp(x->s, s, len) == 0) {
            x->marked &= ~4; // resurrect if it was about to be swept (not possible outside a sweep)
            return x;
        }
    if (g->strcount >= g->strsize) strt_resize(L, g->strsize * 2);
    String *x = lmalloc(L, sizeof(String) + len + 1);
    memset(x, 0, sizeof *x);
    x->gctype = T_STR;
    x->hash = h;
    x->len = len;
    memcpy(x->s, s, len);
    x->s[len] = 0;
    uint32_t b = h & (g->strsize - 1);
    x->hnext = g->strt[b];
    g->strt[b] = x;
    g->strcount++;
    return x;
}

String *str_newz(lua_State *L, const char *s) { return str_new(L, s, strlen(s)); }
int str_eq(String *a, String *b) { return a == b; }

// --- tables ----------------------------------------------------------------------------------

Table *tab_new(lua_State *L, int narr, int nhash) {
    Table *t = (Table *)newobj(L, T_TABLE, sizeof(Table));
    if (narr > 0) tab_resize_array(L, t, (uint32_t)narr);
    if (nhash > 0) {
        uint32_t cap = 4;
        while (cap * 3 / 4 < (uint32_t)nhash) cap *= 2;
        t->node = lmalloc(L, cap * sizeof(Node));
        for (uint32_t i = 0; i < cap; i++) setnil(&t->node[i].key), setnil(&t->node[i].val);
        t->hcap = cap;
    }
    return t;
}

static uint32_t hash_value(const Value *k) {
    switch (k->t) {
    case T_INT: {
        uint64_t x = (uint64_t)k->u.i;
        x ^= x >> 33;
        x *= 0xff51afd7ed558ccdULL;
        x ^= x >> 33;
        return (uint32_t)x;
    }
    case T_FLT: {
        uint64_t x;
        memcpy(&x, &k->u.n, 8);
        x ^= x >> 29;
        x *= 0xbf58476d1ce4e5b9ULL;
        return (uint32_t)(x ^ (x >> 32));
    }
    case T_BOOL: return k->u.b ? 0x9e3779b9u : 0x7f4a7c15u;
    case T_STR: return strv(k)->hash;
    default: {
        uintptr_t p = (uintptr_t)k->u.gc;
        return (uint32_t)((p >> 4) ^ (p >> 20) ^ (p * 0x9e3779b9u));
    }
    }
}

static int key_eq(const Value *a, const Value *b) {
    if (a->t != b->t) return 0;
    switch (a->t) {
    case T_INT: return a->u.i == b->u.i;
    case T_FLT: return a->u.n == b->u.n;
    case T_BOOL: return a->u.b == b->u.b;
    default: return a->u.gc == b->u.gc;
    }
}

// floats with an integer value are stored under the integer
static const Value *norm_key(const Value *k, Value *tmp) {
    if (k->t == T_FLT) {
        lua_Integer i;
        if (flt_to_int(k->u.n, &i)) {
            setint(tmp, i);
            return tmp;
        }
    }
    return k;
}

static Node *find_node(const Table *t, const Value *k) {
    if (!t->hcap) return NULL;
    uint32_t mask = t->hcap - 1, i = hash_value(k) & mask;
    for (;;) {
        Node *n = &t->node[i];
        if (n->key.t == T_NIL) return NULL;
        if (key_eq(&n->key, k)) return n;
        i = (i + 1) & mask;
    }
}

static const Value nilvalue = {{0}, T_NIL};

const Value *tab_getint(Table *t, lua_Integer k) {
    if ((lua_Unsigned)k - 1 < t->asize) return &t->arr[k - 1];
    Value key;
    setint(&key, k);
    Node *n = find_node(t, &key);
    return n ? &n->val : &nilvalue;
}

const Value *tab_getstr(Table *t, String *k) {
    if (!t->hcap) return &nilvalue;
    uint32_t mask = t->hcap - 1, i = k->hash & mask;
    for (;;) {
        Node *n = &t->node[i];
        if (n->key.t == T_NIL) return &nilvalue;
        if (n->key.t == T_STR && strv(&n->key) == k) return &n->val;
        i = (i + 1) & mask;
    }
}

const Value *tab_get(Table *t, const Value *k) {
    switch (k->t) {
    case T_NIL: return &nilvalue;
    case T_INT: return tab_getint(t, k->u.i);
    case T_STR: return tab_getstr(t, strv(k));
    case T_FLT: {
        Value tmp;
        const Value *nk = norm_key(k, &tmp);
        if (nk->t == T_INT) return tab_getint(t, nk->u.i);
        break;
    }
    }
    Node *n = find_node(t, k);
    return n ? &n->val : &nilvalue;
}

void tab_resize_array(lua_State *L, Table *t, uint32_t n) {
    if (n == t->asize) return;
    if (n < t->asize) { // move the tail into the hash part
        uint32_t old = t->asize;
        Value *arr = t->arr;
        t->arr = NULL;
        t->asize = 0;
        Value *keep = lmalloc(L, (n ? n : 1) * sizeof(Value));
        memcpy(keep, arr, n * sizeof(Value));
        t->arr = keep;
        t->asize = n;
        for (uint32_t i = n; i < old; i++)
            if (arr[i].t != T_NIL) tab_setint(L, t, (lua_Integer)i + 1, &arr[i]);
        lfree(L, arr, old * sizeof(Value));
        return;
    }
    t->arr = lrealloc(L, t->arr, t->asize * sizeof(Value), n * sizeof(Value));
    for (uint32_t i = t->asize; i < n; i++) setnil(&t->arr[i]);
    t->asize = n;
}

// the array size that keeps more than half of its slots in use (as Lua does)
static uint32_t compute_asize(uint32_t nums[], uint32_t *total) {
    uint32_t a = 0, na = 0, best = 0;
    for (int i = 0, twotoi = 1; i < 31 && (uint32_t)twotoi / 2 < *total; i++, twotoi *= 2) {
        a += nums[i];
        if (a > (uint32_t)twotoi / 2) {
            best = (uint32_t)twotoi;
            na = a;
        }
    }
    *total = na;
    return best;
}

static int count_int(const Value *k, uint32_t nums[]) {
    if (k->t != T_INT || k->u.i < 1 || k->u.i > (1 << 30)) return 0;
    uint64_t x = (uint64_t)k->u.i;
    int lg = 0;
    while (((uint64_t)1 << lg) < x) lg++;
    nums[lg]++;
    return 1;
}

static void rehash(lua_State *L, Table *t, const Value *extra) {
    uint32_t nums[32] = {0}, nint = 0, total = 0;
    // array part: slices (2^(i-1), 2^i]
    for (uint32_t i = 0; i < t->asize; i++)
        if (t->arr[i].t != T_NIL) {
            Value k;
            setint(&k, (lua_Integer)i + 1);
            nint += (uint32_t)count_int(&k, nums);
            total++;
        }
    for (uint32_t i = 0; i < t->hcap; i++) {
        Node *n = &t->node[i];
        if (n->key.t != T_NIL && n->val.t != T_NIL) {
            nint += (uint32_t)count_int(&n->key, nums);
            total++;
        }
    }
    nint += (uint32_t)count_int(extra, nums);
    total++;
    uint32_t inarr = nint;
    uint32_t asize = compute_asize(nums, &inarr);
    uint32_t nhash = total - inarr;
    // rebuild
    Node *old = t->node;
    uint32_t oldcap = t->hcap;
    uint32_t cap = 0;
    if (nhash > 0) {
        cap = 4;
        while (cap * 3 / 4 < nhash + 1) cap *= 2;
    }
    if (asize > t->asize) tab_resize_array(L, t, asize);
    t->node = cap ? lmalloc(L, cap * sizeof(Node)) : NULL;
    for (uint32_t i = 0; i < cap; i++) setnil(&t->node[i].key), setnil(&t->node[i].val);
    t->hcap = cap;
    t->hused = 0;
    for (uint32_t i = 0; i < oldcap; i++)
        if (old[i].key.t != T_NIL && old[i].val.t != T_NIL) tab_set(L, t, &old[i].key, &old[i].val);
    lfree(L, old, oldcap * sizeof(Node));
    if (asize < t->asize) tab_resize_array(L, t, asize);
}

void tab_set(lua_State *L, Table *t, const Value *k, const Value *v) {
    Value tmp;
    k = norm_key(k, &tmp);
    if (k->t == T_INT && (lua_Unsigned)k->u.i - 1 < t->asize) {
        t->arr[k->u.i - 1] = *v;
        return;
    }
    t->flags = 0;
    Node *n = find_node(t, k);
    if (n) {
        n->val = *v;
        return;
    }
    if (v->t == T_NIL) return;
    if ((t->hused + 1) * 4 > t->hcap * 3) {
        rehash(L, t, k);
        tab_set(L, t, k, v);
        return;
    }
    uint32_t mask = t->hcap - 1, i = hash_value(k) & mask;
    while (t->node[i].key.t != T_NIL) i = (i + 1) & mask;
    t->node[i].key = *k;
    t->node[i].val = *v;
    t->hused++;
}

void tab_setint(lua_State *L, Table *t, lua_Integer k, const Value *v) {
    if ((lua_Unsigned)k - 1 < t->asize) {
        t->arr[k - 1] = *v;
        return;
    }
    Value key;
    setint(&key, k);
    tab_set(L, t, &key, v);
}

void tab_setstr(lua_State *L, Table *t, String *k, const Value *v) {
    Value key;
    setstr(&key, k);
    tab_set(L, t, &key, v);
}

static lua_Integer hash_border(Table *t, lua_Unsigned j) {
    lua_Unsigned i = j++;
    while (tab_getint(t, (lua_Integer)j)->t != T_NIL) {
        i = j;
        if (j > (lua_Unsigned)INT64_MAX / 2) { // overflow: linear search
            i = 1;
            while (tab_getint(t, (lua_Integer)i)->t != T_NIL) i++;
            return (lua_Integer)i - 1;
        }
        j *= 2;
    }
    while (j - i > 1) {
        lua_Unsigned m = (i + j) / 2;
        if (tab_getint(t, (lua_Integer)m)->t == T_NIL) j = m;
        else i = m;
    }
    return (lua_Integer)i;
}

lua_Integer tab_len(Table *t) {
    uint32_t n = t->asize;
    if (n > 0 && t->arr[n - 1].t == T_NIL) {
        uint32_t i = 0, j = n; // arr[i-1] non-nil (or i == 0), arr[j-1] nil
        while (j - i > 1) {
            uint32_t m = (i + j) / 2;
            if (t->arr[m - 1].t == T_NIL) j = m;
            else i = m;
        }
        return i;
    }
    if (!t->hcap) return n;
    return hash_border(t, n);
}

int tab_next(lua_State *L, Table *t, Value *key, Value *val) {
    uint32_t i; // position to start looking at: array slots, then nodes
    if (key->t == T_NIL) i = 0;
    else {
        Value tmp;
        const Value *k = norm_key(key, &tmp);
        if (k->t == T_INT && (lua_Unsigned)k->u.i - 1 < t->asize) i = (uint32_t)k->u.i;
        else {
            Node *n = find_node(t, k);
            if (!n) rt_error(L, "invalid key to 'next'");
            i = t->asize + (uint32_t)(n - t->node) + 1;
        }
    }
    for (; i < t->asize; i++)
        if (t->arr[i].t != T_NIL) {
            setint(key, (lua_Integer)i + 1);
            *val = t->arr[i];
            return 1;
        }
    for (i -= t->asize; i < t->hcap; i++)
        if (t->node[i].key.t != T_NIL && t->node[i].val.t != T_NIL) {
            *key = t->node[i].key;
            *val = t->node[i].val;
            return 1;
        }
    return 0;
}

// --- functions, userdata, threads ------------------------------------------------------------

Proto *proto_new(lua_State *L) { return (Proto *)newobj(L, T_PROTO, sizeof(Proto)); }

LClosure *lclosure_new(lua_State *L, Proto *p) {
    LClosure *c = (LClosure *)newobj(L, T_LFUNC, sizeof(LClosure) + p->nup * sizeof(UpVal *));
    c->p = p;
    c->nup = p->nup;
    return c;
}

CClosure *cclosure_new(lua_State *L, lua_CFunction fn, const char *name, int nup) {
    CClosure *c = (CClosure *)newobj(L, T_CFUNC, sizeof(CClosure) + nup * sizeof(Value));
    c->fn = fn;
    c->name = name;
    c->nup = (uint8_t)nup;
    for (int i = 0; i < nup; i++) setnil(&c->up[i]);
    return c;
}

UpVal *upval_new(lua_State *L) { return (UpVal *)newobj(L, T_UPVAL, sizeof(UpVal)); }

Udata *udata_new(lua_State *L, size_t size) {
    return (Udata *)newobj(L, T_UDATA, sizeof(Udata) + size);
}

static void thread_init(lua_State *L1, lua_State *L) {
    L1->G = L->G;
    L1->stacksize = 64;
    L1->stack = lmalloc(L, L1->stacksize * sizeof(Value));
    for (int i = 0; i < L1->stacksize; i++) setnil(&L1->stack[i]);
    L1->cicap = 8;
    L1->ci = lmalloc(L, L1->cicap * sizeof(CallInfo));
    L1->nci = 1; // a base frame for C
    memset(&L1->ci[0], 0, sizeof(CallInfo));
    L1->ci[0].nresults = -1;
}

lua_State *thread_new(lua_State *L) {
    lua_State *L1 = (lua_State *)newobj(L, T_THREAD, sizeof(lua_State));
    thread_init(L1, L);
    L1->is_coroutine = 1;
    L1->costatus = CO_SUSPENDED;
    return L1;
}

void stack_ensure(lua_State *L, int n) {
    if (L->top + n <= L->stacksize) return;
    int need = L->top + n;
    if (need > MAXSTACK) {
        if (L->stacksize < MAXSTACK + 200) { // room for the error handler
            int old = L->stacksize;
            L->stack = lrealloc(L, L->stack, old * sizeof(Value), (MAXSTACK + 200) * sizeof(Value));
            for (int i = old; i < MAXSTACK + 200; i++) setnil(&L->stack[i]);
            L->stacksize = MAXSTACK + 200;
        }
        rt_error(L, "stack overflow");
    }
    int sz = L->stacksize * 2;
    while (sz < need) sz *= 2;
    if (sz > MAXSTACK) sz = MAXSTACK;
    L->stack = lrealloc(L, L->stack, L->stacksize * sizeof(Value), sz * sizeof(Value));
    for (int i = L->stacksize; i < sz; i++) setnil(&L->stack[i]);
    L->stacksize = sz;
}

void ci_push(lua_State *L) {
    if (L->nci == L->cicap) {
        if (L->cicap >= 220000) rt_error(L, "stack overflow");
        L->ci = lrealloc(L, L->ci, L->cicap * sizeof(CallInfo), L->cicap * 2 * sizeof(CallInfo));
        L->cicap *= 2;
    }
    memset(&L->ci[L->nci], 0, sizeof(CallInfo));
    L->nci++;
}

// --- the collector ---------------------------------------------------------------------------
// marked: 1 = reached this cycle, 2 = fixed (never collected)

static void mark_obj(Global *g, GCObj *o) {
    if (!o || (o->marked & 1)) return;
    o->marked |= 1;
    if (o->gctype == T_STR) return;
    if (g->ngray == g->graycap) {
        size_t cap = g->graycap ? g->graycap * 2 : 256;
        GCObj **ng = realloc(g->gray, cap * sizeof *ng);
        if (!ng) abort();
        g->gray = ng;
        g->graycap = cap;
    }
    g->gray[g->ngray++] = o;
}

#define mark_value(g, v) do { if (iscollectable(v)) mark_obj(g, (v)->u.gc); } while (0)

static void traverse(Global *g, GCObj *o) {
    switch (o->gctype) {
    case T_TABLE: {
        Table *t = (Table *)o;
        mark_obj(g, (GCObj *)t->meta);
        for (uint32_t i = 0; i < t->asize; i++) mark_value(g, &t->arr[i]);
        for (uint32_t i = 0; i < t->hcap; i++) {
            Node *n = &t->node[i];
            if (n->key.t == T_NIL) continue;
            if (n->val.t == T_NIL) { // a dead key: keep it only as a placeholder
                if (iscollectable(&n->key) && !(n->key.u.gc->marked & 1)) {
                    // can't be looked up any more except by next(); keep it alive (cheap and safe)
                }
            }
            mark_value(g, &n->key);
            mark_value(g, &n->val);
        }
        break;
    }
    case T_LFUNC: {
        LClosure *c = (LClosure *)o;
        mark_obj(g, (GCObj *)c->p);
        for (int i = 0; i < c->nup; i++) mark_obj(g, (GCObj *)c->up[i]);
        break;
    }
    case T_CFUNC: {
        CClosure *c = (CClosure *)o;
        for (int i = 0; i < c->nup; i++) mark_value(g, &c->up[i]);
        break;
    }
    case T_UDATA: mark_obj(g, (GCObj *)((Udata *)o)->meta); break;
    case T_UPVAL: {
        UpVal *uv = (UpVal *)o;
        if (uv->open) mark_obj(g, (GCObj *)uv->th);
        else mark_value(g, &uv->closed);
        break;
    }
    case T_PROTO: {
        Proto *p = (Proto *)o;
        mark_obj(g, (GCObj *)p->source);
        for (int i = 0; i < p->nk; i++) mark_value(g, &p->k[i]);
        for (int i = 0; i < p->np; i++) mark_obj(g, (GCObj *)p->p[i]);
        for (int i = 0; i < p->nup; i++) mark_obj(g, (GCObj *)p->upv_names[i]);
        for (int i = 0; i < p->nloc; i++) mark_obj(g, (GCObj *)p->locs[i].name);
        break;
    }
    case T_THREAD: {
        lua_State *th = (lua_State *)o;
        for (int i = 0; i < th->top; i++) mark_value(g, &th->stack[i]);
        // slots above the top may hold stale values: clear them so they don't come back
        for (int i = th->top; i < th->stacksize; i++) setnil(&th->stack[i]);
        for (UpVal *uv = th->openupval; uv; uv = uv->opennext) mark_obj(g, (GCObj *)uv);
        mark_obj(g, (GCObj *)th->resumer);
        break;
    }
    }
}

static size_t obj_size(GCObj *o) {
    switch (o->gctype) {
    case T_TABLE: return sizeof(Table);
    case T_LFUNC: return sizeof(LClosure) + ((LClosure *)o)->nup * sizeof(UpVal *);
    case T_CFUNC: return sizeof(CClosure) + ((CClosure *)o)->nup * sizeof(Value);
    case T_UDATA: return sizeof(Udata) + ((Udata *)o)->size;
    case T_UPVAL: return sizeof(UpVal);
    case T_PROTO: return sizeof(Proto);
    case T_THREAD: return sizeof(lua_State);
    }
    return 0;
}

static void free_obj(lua_State *L, GCObj *o) {
    switch (o->gctype) {
    case T_TABLE: {
        Table *t = (Table *)o;
        lfree(L, t->arr, t->asize * sizeof(Value));
        lfree(L, t->node, t->hcap * sizeof(Node));
        break;
    }
    case T_UDATA: {
        Udata *u = (Udata *)o;
        if (u->fin) u->fin(u->data);
        break;
    }
    case T_UPVAL: {
        UpVal *uv = (UpVal *)o;
        if (uv->open) { // its thread dies with it: unlink
            UpVal **pp = &uv->th->openupval;
            while (*pp && *pp != uv) pp = &(*pp)->opennext;
            if (*pp) *pp = uv->opennext;
        }
        break;
    }
    case T_PROTO: {
        Proto *p = (Proto *)o;
        lfree(L, p->code, p->ncode * sizeof(uint32_t));
        lfree(L, p->lines, p->ncode * sizeof(int));
        lfree(L, p->names, p->ncode * sizeof(int32_t));
        lfree(L, p->k, p->nk * sizeof(Value));
        lfree(L, p->p, p->np * sizeof(Proto *));
        lfree(L, p->upv_instack, p->nup);
        lfree(L, p->upv_idx, p->nup);
        lfree(L, p->upv_names, p->nup * sizeof(String *));
        lfree(L, p->locs, p->nloc * sizeof(LocVar));
        break;
    }
    case T_THREAD: {
        lua_State *th = (lua_State *)o;
        for (UpVal *uv = th->openupval; uv; uv = uv->opennext) { // close them (unreachable anyway)
            uv->closed = th->stack[uv->idx];
            uv->open = 0;
        }
        lfree(L, th->stack, th->stacksize * sizeof(Value));
        lfree(L, th->ci, th->cicap * sizeof(CallInfo));
        lfree(L, th->tbc, th->tbccap * sizeof(int));
        break;
    }
    }
    lfree(L, o, obj_size(o));
}

void gc_collect(lua_State *L) {
    Global *g = L->G;
    if (g->gcrunning) return;
    g->gcrunning = 1;
    // mark
    mark_obj(g, (GCObj *)g->mainthread);
    mark_obj(g, (GCObj *)g->running);
    mark_obj(g, (GCObj *)g->registry);
    mark_obj(g, (GCObj *)g->globals);
    mark_obj(g, (GCObj *)g->strmeta);
    while (g->ngray) traverse(g, g->gray[--g->ngray]);
    // sweep objects; upvalues of dying threads first so they can still unlink
    GCObj **pp = &g->allgc;
    while (*pp) {
        GCObj *o = *pp;
        if (o->marked & 3) {
            o->marked &= ~1;
            pp = &o->gcnext;
        } else if (o->gctype == T_UPVAL && ((UpVal *)o)->open && !(((GCObj *)((UpVal *)o)->th)->marked & 3)) {
            // its thread is going too: detach so freeing the thread doesn't touch it
            ((UpVal *)o)->open = 0;
            *pp = o->gcnext;
            free_obj(L, o);
        } else {
            *pp = o->gcnext;
            free_obj(L, o);
        }
    }
    // sweep strings
    for (uint32_t i = 0; i < g->strsize; i++) {
        String **sp = &g->strt[i];
        while (*sp) {
            String *s = *sp;
            if (s->marked & 3) {
                s->marked &= ~1;
                sp = &s->hnext;
            } else {
                *sp = s->hnext;
                g->strcount--;
                lfree(L, s, sizeof(String) + s->len + 1);
            }
        }
    }
    g->mainthread->marked &= ~1;
    g->threshold = g->totalbytes * 2;
    if (g->threshold < (1u << 20)) g->threshold = 1u << 20;
    g->gcrunning = 0;
}

void gc_check(lua_State *L) {
    Global *g = L->G;
#ifdef LUA_GC_STRESS
    if (!g->gcstopped) gc_collect(L);
#else
    if (g->totalbytes > g->threshold && !g->gcstopped) gc_collect(L);
#endif
}

// --- states ----------------------------------------------------------------------------------

static const char *const tmnames[TM_N] = {
    "__index", "__newindex", "__gc", "__mode", "__len", "__eq",
    "__add", "__sub", "__mul", "__mod", "__pow", "__div", "__idiv",
    "__band", "__bor", "__bxor", "__shl", "__shr", "__unm", "__bnot",
    "__lt", "__le", "__concat", "__call", "__close", "__tostring", "__name",
};

lua_State *state_new(void) {
    Global *g = calloc(1, sizeof(Global));
    lua_State *L = calloc(1, sizeof(lua_State));
    if (!g || !L) return NULL;
    L->gctype = T_THREAD;
    L->marked = 2;
    L->G = g;
    g->mainthread = L;
    g->running = L;
    g->strsize = 512;
    g->strt = calloc(g->strsize, sizeof(String *));
    g->threshold = 1u << 20;
    g->seed[0] = 0x2545f4914f6cdd1dULL;
    g->seed[1] = 0x9e3779b97f4a7c15ULL;
    thread_init(L, L);
    L->costatus = CO_RUNNING;
    for (int i = 0; i < TM_N; i++) {
        g->tmname[i] = str_newz(L, tmnames[i]);
        g->tmname[i]->marked |= 2;
    }
    g->memerr = str_newz(L, "not enough memory");
    g->memerr->marked |= 2;
    g->registry = tab_new(L, 0, 8);
    g->globals = tab_new(L, 0, 64);
    return L;
}

void state_free(lua_State *L) {
    Global *g = L->G;
    vm_close_upvals(L, 0);
    while (g->allgc) {
        GCObj *o = g->allgc;
        g->allgc = o->gcnext;
        free_obj(L, o);
    }
    for (uint32_t i = 0; i < g->strsize; i++) {
        String *s = g->strt[i];
        while (s) {
            String *n = s->hnext;
            free(s);
            s = n;
        }
    }
    free(g->strt);
    free(g->gray);
    free(L->stack);
    free(L->ci);
    free(L->tbc);
    free(L);
    free(g);
}
