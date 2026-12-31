// Values: scalars, arrays, hashes, code and file handles, with reference counts.

static void die_fmt(const char *fmt, ...); // run.c: dies at the current line
static const char *overload_str(SV *sv, size_t *len); // run.c
static bool has_overload(SV *sv);

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fputs("Out of memory!\n", stderr);
        exit(1);
    }
    return p;
}

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        fputs("Out of memory!\n", stderr);
        exit(1);
    }
    return p;
}

static void *xcalloc(size_t n, size_t m) {
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p) {
        fputs("Out of memory!\n", stderr);
        exit(1);
    }
    return p;
}

static char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

static void buf_grow(Buf *b, size_t need) {
    if (b->len + need + 1 <= b->cap) return;
    size_t c = b->cap ? b->cap * 2 : 32;
    while (c < b->len + need + 1) c *= 2;
    b->p = xrealloc(b->p, c);
    b->cap = c;
}

static void buf_add(Buf *b, const char *s, size_t n) {
    buf_grow(b, n);
    if (n) memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void buf_addc(Buf *b, char c) { buf_add(b, &c, 1); }
static void buf_adds(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static void buf_addf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < (int)sizeof tmp) {
        buf_add(b, tmp, n);
        return;
    }
    buf_grow(b, n);
    va_start(ap, fmt);
    vsnprintf(b->p + b->len, n + 1, fmt, ap);
    va_end(ap);
    b->len += n;
}

static char *buf_cstr(Buf *b) {
    buf_grow(b, 0);
    b->p[b->len] = 0;
    return b->p;
}

static uint32_t hash_bytes(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h;
}

// --- interned strings (package and variable names) ---------------------------

static char **intern_tab;
static size_t intern_n, intern_cap;

static const char *intern_n_(const char *s, size_t n) {
    if (intern_n * 2 >= intern_cap) {
        size_t oc = intern_cap;
        char **old = intern_tab;
        intern_cap = oc ? oc * 2 : 1024;
        intern_tab = xcalloc(intern_cap, sizeof(char *));
        for (size_t i = 0; i < oc; i++)
            if (old[i]) {
                size_t j = hash_bytes(old[i], strlen(old[i])) & (intern_cap - 1);
                while (intern_tab[j]) j = (j + 1) & (intern_cap - 1);
                intern_tab[j] = old[i];
            }
        free(old);
    }
    size_t j = hash_bytes(s, n) & (intern_cap - 1);
    while (intern_tab[j]) {
        if (strlen(intern_tab[j]) == n && !memcmp(intern_tab[j], s, n)) return intern_tab[j];
        j = (j + 1) & (intern_cap - 1);
    }
    intern_tab[j] = xstrndup(s, n);
    intern_n++;
    return intern_tab[j];
}

static const char *intern(const char *s) { return intern_n_(s, strlen(s)); }

// --- reference counting ------------------------------------------------------

static void obj_free(Obj *o);

static inline Obj *inc(Obj *o) {
    if (o) o->rc++;
    return o;
}

static inline void dec(Obj *o) {
    if (o && --o->rc <= 0) obj_free(o);
}

#define INC(x) ((void)inc((Obj *)(x)))
#define DEC(x) dec((Obj *)(x))

// freed scalars are kept for reuse: most values live for one statement
static SV *sv_free_list;
static int sv_free_count;

static SV *sv_new(void) {
    SV *s;
    if (sv_free_list) {
        s = sv_free_list;
        sv_free_list = (SV *)s->rv;
        sv_free_count--;
        char *pv = s->pv;
        size_t cap = s->cap;
        memset(s, 0, sizeof *s);
        s->pv = pv;
        s->cap = cap;
    } else {
        s = xcalloc(1, sizeof *s);
    }
    s->rc = 1;
    s->kind = K_SV;
    s->pos = -1;
    return s;
}

static void sv_clear(SV *s); // drops the value, keeping the container

static AV *av_new(void) {
    AV *a = xcalloc(1, sizeof *a);
    a->rc = 1;
    a->kind = K_AV;
    return a;
}

static HV *hv_new(void) {
    HV *h = xcalloc(1, sizeof *h);
    h->rc = 1;
    h->kind = K_HV;
    return h;
}

static void av_clear(AV *a);
static void hv_clear(HV *h);
static void run_destroy(Obj *o); // run.c: calls DESTROY of a blessed object

static void obj_free(Obj *o) {
    if (o->blessed) {
        o->rc = 1; // DESTROY gets a reference to it
        run_destroy(o);
        if (--o->rc > 0) return; // DESTROY kept it alive
    }
    switch (o->kind) {
    case K_SV: {
        SV *s = (SV *)o;
        if (s->f & F_ROK) DEC(s->rv);
        if (sv_free_count < 4096 && s->cap <= 256) {
            s->f = 0;
            s->rv = (Obj *)sv_free_list;
            sv_free_list = s;
            sv_free_count++;
            return;
        }
        free(s->pv);
        break;
    }
    case K_AV: {
        AV *a = (AV *)o;
        av_clear(a);
        free(a->a);
        break;
    }
    case K_HV: {
        HV *h = (HV *)o;
        hv_clear(h);
        free(h->e);
        free(h->idx);
        break;
    }
    case K_CV: {
        CV *c = (CV *)o;
        for (int i = 0; i < c->ncaps; i++) DEC(c->caps[i]);
        free(c->caps);
        DEC(c->constval);
        break;
    }
    case K_IO: {
        IO *io = (IO *)o;
        if (io->f && !io->is_std) {
            if (io->is_pipe) {
                fclose(io->f);
                int st;
                waitpid(io->pid, &st, 0);
            } else
                fclose(io->f);
        }
        if (io->dir) closedir(io->dir);
        free(io->mem);
        DEC(io->memsv);
        free(io->name);
        break;
    }
    case K_ITER: {
        Iter *it = (Iter *)o;
        DEC(it->list);
        DEC(it->acc);
        if (it->ext_free) it->ext_free(it->ext);
        break;
    }
    }
    free(o);
}

// --- scalars -----------------------------------------------------------------

static void sv_ro_check(SV *s) {
    if (s->f & F_RO) die_fmt("Modification of a read-only value attempted");
}

static void sv_clear(SV *s) {
    s->pos = -1;
    if (s->f & F_ROK) {
        Obj *r = s->rv;
        s->f = 0;
        s->rv = NULL;
        DEC(r);
    }
    s->f &= F_RO;
    s->len = 0;
}

static void sv_set_undef(SV *s) {
    sv_ro_check(s);
    sv_clear(s);
}

static void sv_set_iv(SV *s, int64_t v) {
    sv_ro_check(s);
    sv_clear(s);
    s->iv = v;
    s->f |= F_IOK;
}

static void sv_set_nv(SV *s, double v) {
    sv_ro_check(s);
    sv_clear(s);
    s->nv = v;
    s->f |= F_NOK;
}

static void sv_set_num(SV *s, double v) {
    if (v == floor(v) && fabs(v) < 9.2e18)
        sv_set_iv(s, (int64_t)v);
    else
        sv_set_nv(s, v);
}

static void sv_grow(SV *s, size_t n) {
    if (n + 1 <= s->cap) return;
    size_t c = s->cap ? s->cap : 16;
    while (c < n + 1) c *= 2;
    s->pv = xrealloc(s->pv, c);
    s->cap = c;
}

static void sv_set_pvn(SV *s, const char *p, size_t n) {
    sv_ro_check(s);
    if (s->f & F_ROK) sv_clear(s);
    if (p >= s->pv && p < s->pv + s->cap && s->pv) { // copying from itself
        memmove(s->pv, p, n);
    } else {
        sv_grow(s, n);
        if (n) memcpy(s->pv, p, n);
    }
    s->pv[n] = 0;
    s->len = n;
    s->f = (s->f & F_RO) | F_POK;
}

static void sv_set_pv(SV *s, const char *p) { sv_set_pvn(s, p, strlen(p)); }

static void sv_cat(SV *s, const char *p, size_t n);

static void sv_set_rv(SV *s, Obj *o) { // takes a reference to o
    sv_ro_check(s);
    INC(o);
    sv_clear(s);
    s->rv = o;
    s->f |= F_ROK;
}

static SV *sv_iv(int64_t v) {
    SV *s = sv_new();
    s->iv = v;
    s->f = F_IOK;
    return s;
}

static SV *sv_nv(double v) {
    SV *s = sv_new();
    s->nv = v;
    s->f = F_NOK;
    return s;
}

static SV *sv_num(double v) {
    SV *s = sv_new();
    sv_set_num(s, v);
    return s;
}

static SV *sv_pvn(const char *p, size_t n) {
    SV *s = sv_new();
    sv_set_pvn(s, p, n);
    return s;
}

static SV *sv_pv(const char *p) { return sv_pvn(p, strlen(p)); }

static SV *sv_rv(Obj *o) { // a new reference (takes its own count)
    SV *s = sv_new();
    s->rv = inc(o);
    s->f = F_ROK;
    return s;
}

static SV *sv_rv_noinc(Obj *o) { // a new reference that owns o's count
    SV *s = sv_new();
    s->rv = o;
    s->f = F_ROK;
    return s;
}

static bool sv_defined(SV *s) { return s && (s->f & (F_IOK | F_NOK | F_POK | F_ROK)); }

static void fmt_nv(char *out, size_t n, double v) {
    if (isnan(v))
        snprintf(out, n, "NaN");
    else if (isinf(v))
        snprintf(out, n, v < 0 ? "-Inf" : "Inf");
    else if (v == floor(v) && fabs(v) < 1e15)
        snprintf(out, n, "%.0f", v == 0 ? 0.0 : v);
    else {
        snprintf(out, n, "%.15g", v);
    }
}

static const char *reftype_name(Obj *o) {
    switch (o->kind) {
    case K_SV: return (((SV *)o)->f & F_ROK) ? "REF" : "SCALAR";
    case K_AV: return "ARRAY";
    case K_HV: return "HASH";
    case K_CV: return "CODE";
    case K_IO: return "GLOB";
    }
    return "SCALAR";
}

// the string form of a scalar; *len gets its length. The pointer stays valid
// until the scalar changes (numbers keep their string form as a cache).
static const char *sv_str(SV *s, size_t *len) {
    size_t dummy;
    if (!len) len = &dummy;
    if (!s) {
        *len = 0;
        return "";
    }
    if (s->f & F_POK) {
        *len = s->len;
        return s->pv ? s->pv : "";
    }
    char tmp[128];
    if (s->f & F_ROK) {
        if (s->rv->kind == K_SV && s->rv->blessed && !strcmp(s->rv->blessed, "Regexp")) // qr//
            return sv_str((SV *)s->rv, len);
        if (s->rv->blessed && has_overload(s)) {
            const char *r = overload_str(s, len);
            if (r) return r;
        }
        if (s->rv->blessed)
            snprintf(tmp, sizeof tmp, "%s=%s(0x%lx)", s->rv->blessed, reftype_name(s->rv), (unsigned long)(uintptr_t)s->rv);
        else
            snprintf(tmp, sizeof tmp, "%s(0x%lx)", reftype_name(s->rv), (unsigned long)(uintptr_t)s->rv);
        // not cached: the reference must stay a reference
        static char rbuf[4][128];
        static int ri;
        ri = (ri + 1) & 3;
        strcpy(rbuf[ri], tmp);
        *len = strlen(tmp);
        return rbuf[ri];
    }
    if (s->f & F_IOK)
        snprintf(tmp, sizeof tmp, "%lld", (long long)s->iv);
    else if (s->f & F_NOK)
        fmt_nv(tmp, sizeof tmp, s->nv);
    else {
        *len = 0;
        return "";
    }
    size_t n = strlen(tmp);
    sv_grow(s, n);
    memcpy(s->pv, tmp, n + 1);
    s->len = n;
    s->f |= F_POK | F_NUMSTR;
    *len = n;
    return s->pv;
}

static char *sv_strdup(SV *s) {
    size_t n;
    const char *p = sv_str(s, &n);
    return xstrndup(p, n);
}

// parses the number at the start of p (Perl's rules: leading space, then
// as much as looks like a number). Returns true if it is an integer.
static bool ci_prefix(const char *p, const char *w) { // case-blind prefix
    for (; *w; p++, w++)
        if (tolower((unsigned char)*p) != *w) return false;
    return true;
}

static bool parse_num(const char *p, size_t n, int64_t *iv, double *nv, bool *whole) {
    size_t i = 0;
    while (i < n && isspace((unsigned char)p[i])) i++;
    size_t start = i;
    bool neg = false;
    if (i < n && (p[i] == '+' || p[i] == '-')) neg = p[i++] == '-';
    // Inf / NaN
    if (i + 3 <= n && (ci_prefix(p + i, "inf") || ci_prefix(p + i, "nan"))) {
        bool isnan_ = ci_prefix(p + i, "nan");
        *nv = isnan_ ? NAN : (neg ? -INFINITY : INFINITY);
        if (whole) *whole = false;
        return false;
    }
    size_t ds = i;
    int64_t v = 0;
    bool ovf = false;
    while (i < n && isdigit((unsigned char)p[i])) {
        if (v > (INT64_MAX - 9) / 10) ovf = true;
        v = v * 10 + (p[i] - '0');
        i++;
    }
    bool isint = i > ds && !ovf;
    bool frac = false;
    if (i < n && p[i] == '.') {
        size_t j = i + 1;
        while (j < n && isdigit((unsigned char)p[j])) j++;
        if (j > i + 1 || i > ds) {
            frac = true;
            i = j;
        }
    }
    if (i > ds && i < n && (p[i] == 'e' || p[i] == 'E')) {
        size_t j = i + 1;
        if (j < n && (p[j] == '+' || p[j] == '-')) j++;
        if (j < n && isdigit((unsigned char)p[j])) {
            while (j < n && isdigit((unsigned char)p[j])) j++;
            frac = true;
            i = j;
        }
    }
    if (whole) {
        size_t j = i;
        while (j < n && isspace((unsigned char)p[j])) j++;
        *whole = i > ds && j == n;
    }
    if (i == ds) {
        *iv = 0;
        *nv = 0;
        return true;
    }
    if (isint && !frac) {
        *iv = neg ? -v : v;
        *nv = (double)*iv;
        return true;
    }
    char tmp[128];
    size_t l = i - start < sizeof tmp - 1 ? i - start : sizeof tmp - 1;
    memcpy(tmp, p + start, l);
    tmp[l] = 0;
    *nv = strtod(tmp, NULL);
    return false;
}

static bool looks_like_number(SV *s) {
    if (!s) return false;
    if (s->f & (F_IOK | F_NOK)) return true;
    if (!(s->f & F_POK)) return false;
    int64_t iv;
    double nv;
    bool whole;
    parse_num(s->pv, s->len, &iv, &nv, &whole);
    return whole;
}

static double sv_overload_num(SV *s); // run.c

// numeric value: returns true (and sets *iv) if it is an integer
static bool sv_numval(SV *s, int64_t *iv, double *nv) {
    if (!s) {
        *iv = 0;
        *nv = 0;
        return true;
    }
    if (s->f & F_IOK) {
        *iv = s->iv;
        *nv = (double)s->iv;
        return true;
    }
    if (s->f & F_NOK) {
        *nv = s->nv;
        return false;
    }
    if (s->f & F_ROK) {
        if (s->rv->blessed && has_overload(s)) {
            *nv = sv_overload_num(s);
            if (*nv == floor(*nv) && fabs(*nv) < 9e18) {
                *iv = (int64_t)*nv;
                return true;
            }
            return false;
        }
        *iv = (int64_t)(uintptr_t)s->rv;
        *nv = (double)*iv;
        return true;
    }
    if (s->f & F_POK) return parse_num(s->pv, s->len, iv, nv, NULL);
    *iv = 0;
    *nv = 0;
    return true;
}

static double sv_nvval(SV *s) {
    int64_t iv;
    double nv;
    return sv_numval(s, &iv, &nv) ? (double)iv : nv;
}

static int64_t sv_ivval(SV *s) {
    int64_t iv;
    double nv;
    if (sv_numval(s, &iv, &nv)) return iv;
    if (isnan(nv)) return 0;
    if (nv >= 9.2e18) return INT64_MAX;
    if (nv <= -9.2e18) return INT64_MIN;
    return (int64_t)nv;
}

static bool sv_overload_bool(SV *s, bool *out); // run.c

static bool sv_true(SV *s) {
    if (!s) return false;
    if (s->f & F_ROK) {
        bool b;
        if (s->rv->blessed && has_overload(s) && sv_overload_bool(s, &b)) return b;
        return true;
    }
    if (s->f & F_POK) return !(s->len == 0 || (s->len == 1 && s->pv[0] == '0'));
    if (s->f & F_IOK) return s->iv != 0;
    if (s->f & F_NOK) return s->nv != 0;
    return false;
}

// copies the value of src into dst (dst keeps its identity)
static void sv_set(SV *dst, SV *src) {
    if (dst == src) return;
    sv_ro_check(dst);
    if (!src || !(src->f & (F_IOK | F_NOK | F_POK | F_ROK))) {
        sv_clear(dst);
        return;
    }
    if (src->f & F_ROK) {
        sv_set_rv(dst, src->rv);
        return;
    }
    if ((src->f & F_POK) && !(src->f & F_NUMSTR)) {
        sv_set_pvn(dst, src->pv, src->len);
        return;
    }
    if (src->f & F_IOK)
        sv_set_iv(dst, src->iv);
    else if (src->f & F_NOK)
        sv_set_nv(dst, src->nv);
}

static SV *sv_copy(SV *src) {
    SV *s = sv_new();
    sv_set(s, src);
    return s;
}

static void sv_cat(SV *s, const char *p, size_t n) {
    sv_ro_check(s);
    if (!(s->f & F_POK) || (s->f & F_NUMSTR) || (s->f & F_ROK)) {
        size_t l;
        const char *cur = sv_str(s, &l);
        char *tmp = xstrndup(cur, l);
        sv_set_pvn(s, tmp, l);
        free(tmp);
    }
    if (p >= s->pv && p < s->pv + s->cap) { // appending a piece of itself
        char *tmp = xstrndup(p, n);
        sv_grow(s, s->len + n);
        memcpy(s->pv + s->len, tmp, n);
        free(tmp);
    } else {
        sv_grow(s, s->len + n);
        memcpy(s->pv + s->len, p, n);
    }
    s->len += n;
    s->pv[s->len] = 0;
    s->f = (s->f & F_RO) | F_POK;
}

static void sv_cat_sv(SV *s, SV *o) {
    size_t n;
    const char *p = sv_str(o, &n);
    sv_cat(s, p, n);
}

// --- arrays ------------------------------------------------------------------

static void av_clear(AV *a) {
    for (size_t i = 0; i < a->len; i++) DEC(a->a[a->off + i]);
    a->off = 0;
    a->len = 0;
}

static void av_reserve(AV *a, size_t n) { // room for n entries from a->off
    if (a->off + n <= a->cap) return;
    if (a->off > 0 && n <= a->cap) {
        memmove(a->a, a->a + a->off, a->len * sizeof(SV *));
        a->off = 0;
        return;
    }
    size_t c = a->cap ? a->cap * 2 : 8;
    while (c < n) c *= 2;
    if (a->off) {
        memmove(a->a, a->a + a->off, a->len * sizeof(SV *));
        a->off = 0;
    }
    a->a = xrealloc(a->a, c * sizeof(SV *));
    a->cap = c;
}

static void av_push(AV *a, SV *v) { // takes v's count
    av_reserve(a, a->len + 1);
    a->a[a->off + a->len++] = v;
}

static SV *av_pop(AV *a) { // gives a count
    if (!a->len) return NULL;
    SV *v = a->a[a->off + --a->len];
    return v;
}

static SV *av_shift(AV *a) {
    if (!a->len) return NULL;
    SV *v = a->a[a->off++];
    a->len--;
    if (!a->len) a->off = 0;
    return v;
}

static void av_unshift(AV *a, SV **v, size_t n) { // takes counts
    if (a->off >= n) {
        a->off -= n;
    } else {
        av_reserve(a, a->len + n);
        memmove(a->a + a->off + n, a->a + a->off, a->len * sizeof(SV *));
    }
    memcpy(a->a + a->off, v, n * sizeof(SV *));
    a->len += n;
}

static SV *av_fetch(AV *a, int64_t i) { // borrowed, NULL if none
    if (i < 0) i += a->len;
    if (i < 0 || (size_t)i >= a->len) return NULL;
    return a->a[a->off + i];
}

static void av_fill(AV *a, size_t n) { // set the length
    if (n < a->len) {
        for (size_t i = n; i < a->len; i++) DEC(a->a[a->off + i]);
        a->len = n;
        return;
    }
    av_reserve(a, n);
    for (size_t i = a->len; i < n; i++) a->a[a->off + i] = NULL;
    a->len = n;
}

static SV *av_fetch_lv(AV *a, int64_t i) { // the element, made if missing (borrowed)
    if (i < 0) {
        i += a->len;
        if (i < 0) die_fmt("Modification of non-creatable array value attempted, subscript %lld", (long long)(i - (int64_t)a->len));
    }
    if ((size_t)i >= a->len) av_fill(a, i + 1);
    SV **p = &a->a[a->off + i];
    if (!*p) *p = sv_new();
    return *p;
}

static void av_store(AV *a, int64_t i, SV *v) { // takes v's count
    if (i < 0) i += a->len;
    if (i < 0) {
        DEC(v);
        return;
    }
    if ((size_t)i >= a->len) av_fill(a, i + 1);
    SV **p = &a->a[a->off + i];
    DEC(*p);
    *p = v;
}

// --- hashes ------------------------------------------------------------------

static void hv_clear(HV *h) {
    for (size_t i = 0; i < h->ne; i++)
        if (h->e[i].v) {
            free(h->e[i].k);
            DEC(h->e[i].v);
        }
    h->n = h->ne = 0;
    h->iter = 0;
    if (h->idx)
        for (size_t i = 0; i < h->isz; i++) h->idx[i] = -1;
}

static void hv_rehash(HV *h) {
    // squeeze out deleted entries
    size_t j = 0;
    for (size_t i = 0; i < h->ne; i++)
        if (h->e[i].v) {
            if (h->iter > j && h->iter <= i) h->iter = j;
            h->e[j++] = h->e[i];
        }
    if (h->iter > j) h->iter = j;
    h->ne = j;
    size_t isz = 16;
    while (isz < (h->n + 1) * 2) isz *= 2;
    if (isz != h->isz) {
        free(h->idx);
        h->idx = xmalloc(isz * sizeof(int32_t));
        h->isz = isz;
    }
    for (size_t i = 0; i < isz; i++) h->idx[i] = -1;
    for (size_t i = 0; i < h->ne; i++) {
        size_t s = h->e[i].h & (isz - 1);
        while (h->idx[s] >= 0) s = (s + 1) & (isz - 1);
        h->idx[s] = (int32_t)i;
    }
}

static int64_t hv_find(HV *h, const char *k, size_t n, uint32_t hh) {
    if (!h->isz) return -1;
    size_t s = hh & (h->isz - 1);
    while (h->idx[s] >= 0) {
        HEnt *e = &h->e[h->idx[s]];
        if (e->v && e->h == hh && e->klen == n && !memcmp(e->k, k, n)) return h->idx[s];
        s = (s + 1) & (h->isz - 1);
    }
    return -1;
}

static SV *hv_fetch(HV *h, const char *k, size_t n) { // borrowed or NULL
    int64_t i = hv_find(h, k, n, hash_bytes(k, n));
    return i < 0 ? NULL : h->e[i].v;
}

static SV *hv_fetchs(HV *h, const char *k) { return hv_fetch(h, k, strlen(k)); }

static SV **hv_slot(HV *h, const char *k, size_t n) { // the entry, made if missing
    uint32_t hh = hash_bytes(k, n);
    int64_t i = hv_find(h, k, n, hh);
    if (i >= 0) return &h->e[i].v;
    if (h->ne + 1 > h->cap) {
        h->cap = h->cap ? h->cap * 2 : 8;
        h->e = xrealloc(h->e, h->cap * sizeof(HEnt));
    }
    if ((h->ne + 1) * 2 > h->isz) {
        hv_rehash(h);
        if (h->ne + 1 > h->cap) {
            h->cap *= 2;
            h->e = xrealloc(h->e, h->cap * sizeof(HEnt));
        }
    }
    HEnt *e = &h->e[h->ne];
    e->k = xstrndup(k, n);
    e->klen = n;
    e->h = hh;
    e->v = NULL;
    size_t s = hh & (h->isz - 1);
    while (h->idx[s] >= 0) s = (s + 1) & (h->isz - 1);
    h->idx[s] = (int32_t)h->ne;
    h->ne++;
    h->n++;
    return &e->v;
}

static SV *hv_fetch_lv(HV *h, const char *k, size_t n) { // borrowed, made if missing
    SV **p = hv_slot(h, k, n);
    if (!*p) *p = sv_new();
    return *p;
}

static void hv_store(HV *h, const char *k, size_t n, SV *v) { // takes v's count
    SV **p = hv_slot(h, k, n);
    SV *old = *p;
    *p = v;
    DEC(old);
}

static void hv_stores(HV *h, const char *k, SV *v) { hv_store(h, k, strlen(k), v); }

static SV *hv_delete(HV *h, const char *k, size_t n) { // gives a count, or NULL
    int64_t i = hv_find(h, k, n, hash_bytes(k, n));
    if (i < 0) return NULL;
    HEnt *e = &h->e[i];
    SV *v = e->v;
    free(e->k);
    e->k = NULL;
    e->v = NULL;
    h->n--;
    // the slot stays in idx as a tombstone (v == NULL); squeeze now and then
    if (h->ne > 16 && h->n < h->ne / 2) hv_rehash(h);
    if (h->n == 0) {
        h->ne = 0;
        h->iter = 0;
        if (h->idx)
            for (size_t j = 0; j < h->isz; j++) h->idx[j] = -1;
    }
    return v;
}

// --- code and file handles ---------------------------------------------------

static CV *cv_new(void) {
    CV *c = xcalloc(1, sizeof *c);
    c->rc = 1;
    c->kind = K_CV;
    return c;
}

static IO *io_new(void) {
    IO *io = xcalloc(1, sizeof *io);
    io->rc = 1;
    io->kind = K_IO;
    return io;
}

static Iter *iter_new(void) {
    Iter *it = xcalloc(1, sizeof *it);
    it->rc = 1;
    it->kind = K_ITER;
    return it;
}

// --- the symbol table --------------------------------------------------------

static GV **gv_tab;
static size_t gv_n, gv_cap;

static GV *gv_lookup(const char *full, size_t n, bool create) {
    if (gv_n * 2 >= gv_cap) {
        size_t oc = gv_cap;
        GV **old = gv_tab;
        gv_cap = oc ? oc * 2 : 1024;
        gv_tab = xcalloc(gv_cap, sizeof(GV *));
        for (size_t i = 0; i < oc; i++)
            if (old[i]) {
                size_t j = hash_bytes(old[i]->name, strlen(old[i]->name)) & (gv_cap - 1);
                while (gv_tab[j]) j = (j + 1) & (gv_cap - 1);
                gv_tab[j] = old[i];
            }
        free(old);
    }
    size_t j = hash_bytes(full, n) & (gv_cap - 1);
    while (gv_tab[j]) {
        if (strlen(gv_tab[j]->name) == n && !memcmp(gv_tab[j]->name, full, n)) return gv_tab[j];
        j = (j + 1) & (gv_cap - 1);
    }
    if (!create) return NULL;
    GV *g = xcalloc(1, sizeof *g);
    g->name = intern_n_(full, n);
    const char *sep = NULL;
    for (const char *p = g->name; p[0] && p[1]; p++)
        if (p[0] == ':' && p[1] == ':') sep = p;
    if (sep) {
        g->pkg = intern_n_(g->name, sep - g->name);
        g->base = intern(sep + 2);
    } else {
        g->pkg = intern("main");
        g->base = g->name;
    }
    gv_tab[j] = g;
    gv_n++;
    return g;
}

static bool is_special_main_name(const char *n, size_t len) {
    if (len == 1 && !isalpha((unsigned char)n[0])) return true; // punctuation, $_, $0, digits
    if (len >= 1 && isdigit((unsigned char)n[0])) return true;
    static const char *names[] = {"ENV", "INC", "ARGV", "ARGVOUT", "STDIN", "STDOUT", "STDERR", "SIG", "_", "0", NULL};
    for (int i = 0; names[i]; i++)
        if (strlen(names[i]) == len && !memcmp(names[i], n, len)) return true;
    if (len >= 1 && n[0] == '^') return true;
    return false;
}

// looks up `name` as seen in package `pkg` ("x", "Foo::x", "::x")
static GV *gv_fetch(const char *pkg, const char *name, size_t n, bool create) {
    char tmp[512];
    if (n >= 2 && name[0] == ':' && name[1] == ':') {
        snprintf(tmp, sizeof tmp, "main%.*s", (int)n, name);
        return gv_lookup(tmp, strlen(tmp), create);
    }
    for (size_t i = 0; i + 1 < n; i++)
        if (name[i] == ':' && name[i + 1] == ':') {
            if (i == 4 && !memcmp(name, "main", 4)) return gv_lookup(name, n, create);
            return gv_lookup(name, n, create);
        }
    for (size_t i = 0; i < n; i++)
        if (name[i] == '\'') { // old package separator Foo'bar
            snprintf(tmp, sizeof tmp, "%.*s::%.*s", (int)i, name, (int)(n - i - 1), name + i + 1);
            return gv_lookup(tmp, strlen(tmp), create);
        }
    if (is_special_main_name(name, n)) pkg = "main";
    snprintf(tmp, sizeof tmp, "%s::%.*s", pkg, (int)n, name);
    return gv_lookup(tmp, strlen(tmp), create);
}

static GV *gv_fetchs(const char *full) { return gv_lookup(full, strlen(full), true); }

static SV *gv_sv(GV *g) {
    if (!g->sv) g->sv = sv_new();
    return g->sv;
}

static AV *gv_av(GV *g) {
    if (!g->av) g->av = av_new();
    return g->av;
}

static HV *gv_hv(GV *g) {
    if (!g->hv) g->hv = hv_new();
    return g->hv;
}

static SV *global_sv(const char *full) { return gv_sv(gv_fetchs(full)); }
static AV *global_av(const char *full) { return gv_av(gv_fetchs(full)); }
static HV *global_hv(const char *full) { return gv_hv(gv_fetchs(full)); }

static bool pkg_exists(const char *pkg) { // has any symbol in it
    size_t n = strlen(pkg);
    for (size_t i = 0; i < gv_cap; i++) {
        GV *g = gv_tab[i];
        if (g && !strncmp(g->name, pkg, n) && g->name[n] == ':' && g->name[n + 1] == ':' && (g->cv || g->av || g->sv))
            return true;
    }
    return false;
}
