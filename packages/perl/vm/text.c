// Text: pattern matching (m//, s///, tr///, split), sprintf, sorting.

// --- the last successful match ($1, $&, ...) ---------------------------------

static struct {
    char *s;
    size_t n;
    int64_t *caps;
    int ncaps; // 2 per group, with group 0
} lm;

static void set_last_match(Regex *re, const char *s, size_t n, int64_t *caps) {
    if (lm.s != s) {
        free(lm.s);
        lm.s = xstrndup(s, n);
    }
    lm.n = n;
    int nc = 2 * (re->ngroups + 1);
    lm.caps = xrealloc(lm.caps, nc * sizeof(int64_t));
    memcpy(lm.caps, caps, nc * sizeof(int64_t));
    lm.ncaps = nc;
    // named groups go to %+
    bool named = false;
    for (int g = 1; g <= re->ngroups; g++)
        if (re->names && re->names[g]) named = true;
    if (named) {
        HV *plus = global_hv("main::+");
        hv_clear(plus);
        for (int g = 1; g <= re->ngroups; g++)
            if (re->names[g] && caps[2 * g] >= 0 && !hv_fetchs(plus, re->names[g]))
                hv_stores(plus, re->names[g], sv_pvn(s + caps[2 * g], caps[2 * g + 1] - caps[2 * g]));
    }
}

static SV *group_sv(int g) {
    if (!lm.s || 2 * g + 1 >= lm.ncaps || lm.caps[2 * g] < 0 || lm.caps[2 * g + 1] < 0) return sv_new();
    return sv_pvn(lm.s + lm.caps[2 * g], lm.caps[2 * g + 1] - lm.caps[2 * g]);
}

static void op_matchvar(int n) {
    if (n >= 0) {
        PUSH(group_sv(n));
        return;
    }
    if (!lm.s) {
        if (n > -10) PUSH(sv_new());
        return;
    }
    switch (n) {
    case -1: PUSH(sv_pvn(lm.s, lm.caps[0])); break;
    case -2: PUSH(sv_pvn(lm.s + lm.caps[1], lm.n - lm.caps[1])); break;
    case -3: {
        int last = 0;
        for (int g = lm.ncaps / 2 - 1; g >= 1; g--)
            if (lm.caps[2 * g] >= 0) {
                last = g;
                break;
            }
        PUSH(last ? group_sv(last) : sv_new());
        break;
    }
    case -10: case -11:
        for (int g = 0; g < lm.ncaps / 2; g++) PUSH(lm.caps[2 * g] >= 0 ? sv_iv(lm.caps[2 * g + (n == -11)]) : sv_new());
        break;
    }
}

// --- compiled patterns from strings (cached) ---------------------------------

typedef struct RxCacheEnt {
    char *pat;
    size_t len;
    int flags;
    Regex *re;
} RxCacheEnt;

static RxCacheEnt rx_cache[128];
static int rx_cache_next;

static Regex *regex_for(const char *pat, size_t len, int flags) {
    for (int i = 0; i < 128; i++)
        if (rx_cache[i].re && rx_cache[i].flags == flags && rx_cache[i].len == len && !memcmp(rx_cache[i].pat, pat, len))
            return rx_cache[i].re;
    char err[600];
    Regex *re = rx_compile(pat, len, flags, err, sizeof err);
    if (!re) die_fmt("%s", err);
    RxCacheEnt *e = &rx_cache[rx_cache_next];
    rx_cache_next = (rx_cache_next + 1) % 128;
    // a pattern evicted from the cache may still be running: keep it
    e->pat = xstrndup(pat, len);
    e->len = len;
    e->flags = flags;
    e->re = re;
    return re;
}

static Regex *regex_from_sv(SV *p, const char *flags) {
    size_t l;
    const char *s = sv_str(p, &l);
    if (l == 0 && lm.s && 0) {
    }
    return regex_for(s, l, rx_flags_from(flags));
}

static SV *make_qr(Regex *re, const char *flags) {
    // a Regexp object: a blessed scalar holding (?^flags:pattern)
    Buf b = {0};
    buf_adds(&b, "(?^");
    for (const char *f = flags; *f; f++)
        if (strchr("imsxn", *f)) buf_addc(&b, *f);
    buf_addc(&b, ':');
    buf_add(&b, re->src, re->srclen);
    buf_addc(&b, ')');
    SV *inner = sv_pvn(b.p, b.len);
    free(b.p);
    inner->blessed = intern("Regexp");
    SV *r = sv_rv_noinc((Obj *)inner);
    return r;
}

static const char *match_target(SV *t, size_t *n) { return sv_str(t, n); }

static void op_match(Frame *f, int ri, int flags, int pconst) {
    int fl = flags & 0xff, ctx = flags >> 8;
    bool g = fl & 1, neg = fl & 16, keep_pos = fl & 4;
    Regex *re;
    SV *pat = NULL;
    if (ri >= 0)
        re = f->p->ptrs[ri];
    else {
        pat = pops();
        re = regex_from_sv(pat, f->p->consts[pconst]->pv);
    }
    SV *t = as_sv(pop());
    size_t n;
    const char *s0 = match_target(t, &n);
    char *s = xstrndup(s0, n);
    int nc = 2 * (re->ngroups + 1);
    int64_t *caps = xmalloc(nc * sizeof(int64_t));
    if (!g) {
        bool ok = rx_exec(re, s, n, 0, caps, false);
        if (ok) set_last_match(re, s, n, caps);
        if (ctx == CTX_LIST && !neg) {
            if (ok) {
                if (re->ngroups == 0) PUSH(sv_iv(1));
                else
                    for (int i = 1; i <= re->ngroups; i++)
                        PUSH(caps[2 * i] >= 0 ? sv_pvn(s + caps[2 * i], caps[2 * i + 1] - caps[2 * i]) : sv_new());
            }
        } else
            PUSH(bool_sv(ok != neg));
    } else if (ctx == CTX_LIST && !neg) {
        size_t pos = t->pos >= 0 && (size_t)t->pos <= n ? (size_t)t->pos : 0;
        bool notempty = false;
        bool any = false;
        while (pos <= n && rx_exec(re, s, n, pos, caps, notempty)) {
            any = true;
            if (re->ngroups == 0) PUSH(sv_pvn(s + caps[0], caps[1] - caps[0]));
            else
                for (int i = 1; i <= re->ngroups; i++)
                    PUSH(caps[2 * i] >= 0 ? sv_pvn(s + caps[2 * i], caps[2 * i + 1] - caps[2 * i]) : sv_new());
            set_last_match(re, s, n, caps);
            notempty = caps[0] == caps[1];
            pos = caps[1];
        }
        (void)any;
        t->pos = -1;
    } else {
        size_t pos = t->pos >= 0 && (size_t)t->pos <= n ? (size_t)t->pos : 0;
        bool notempty = t->pos >= 0 && (t->f & 64);
        bool ok = rx_exec(re, s, n, pos, caps, notempty);
        if (ok) {
            set_last_match(re, s, n, caps);
            t->pos = (int)caps[1];
            if (caps[0] == caps[1]) t->f |= 64;
            else t->f &= ~64;
        } else if (!keep_pos)
            t->pos = -1;
        PUSH(bool_sv(ok != neg));
    }
    free(caps);
    free(s);
    DEC(t);
    DEC(pat);
}

// --- s/// --------------------------------------------------------------------

typedef struct SubstState {
    SV *target;
    char *orig;
    size_t olen;
    Buf out;
    size_t last_end;
    Regex *re;
    int64_t *caps;
    int flags;
    int64_t count;
} SubstState;

static void subst_free(void *p) {
    SubstState *st = p;
    DEC(st->target);
    free(st->orig);
    free(st->out.p);
    free(st->caps);
    free(st);
}

static void op_subst_init(Frame *f, int slot, int ri, int flags, int *pc, int done) {
    int fl = flags & 0xff;
    Regex *re;
    SV *pat = NULL;
    if (ri >= 0)
        re = f->p->ptrs[ri];
    else {
        pat = pops();
        re = regex_from_sv(pat, f->p->consts[flags >> 8]->pv);
    }
    SV *t = as_sv(pop());
    size_t n;
    const char *s = sv_str(t, &n);
    SubstState *st = xcalloc(1, sizeof *st);
    st->target = t;
    st->orig = xstrndup(s, n);
    st->olen = n;
    st->re = re;
    st->flags = fl;
    st->caps = xmalloc(2 * (re->ngroups + 1) * sizeof(int64_t));
    DEC(pat);
    if (!rx_exec(re, st->orig, n, 0, st->caps, false)) {
        if (fl & 2) PUSH(sv_pvn(st->orig, n));
        else PUSH(inc((Obj *)sv_no));
        subst_free(st);
        *pc = done;
        return;
    }
    set_last_match(re, st->orig, n, st->caps);
    Iter *it = iter_new();
    it->ext = st;
    it->ext_free = subst_free;
    iter_set(f, slot, (Obj *)it);
}

static bool op_subst_next(Frame *f, int slot) {
    Iter *it = (Iter *)f->pad[slot];
    SubstState *st = it->ext;
    SV *repl = as_sv(pop());
    size_t rl;
    const char *r = sv_str(repl, &rl);
    buf_add(&st->out, st->orig + st->last_end, st->caps[0] - st->last_end);
    buf_add(&st->out, r, rl);
    DEC(repl);
    st->last_end = st->caps[1];
    st->count++;
    if (st->flags & 1) {
        bool notempty = st->caps[0] == st->caps[1];
        size_t from = st->caps[1];
        if (from <= st->olen && rx_exec(st->re, st->orig, st->olen, from, st->caps, notempty)) {
            set_last_match(st->re, st->orig, st->olen, st->caps);
            return true;
        }
    }
    buf_add(&st->out, st->orig + st->last_end, st->olen - st->last_end);
    if (st->flags & 2) {
        PUSH(sv_pvn(st->out.p ? st->out.p : "", st->out.len));
    } else {
        sv_set_pvn(st->target, st->out.p ? st->out.p : "", st->out.len);
        PUSH(sv_iv(st->count));
    }
    iter_set(f, slot, NULL);
    return false;
}

// --- tr/// -------------------------------------------------------------------

static void op_trans(Frame *f, TransTable *t, int squeeze) {
    (void)f;
    SV *target = as_sv(pop());
    size_t n;
    const char *s = sv_str(target, &n);
    char *out = xmalloc(n + 1);
    size_t o = 0;
    int64_t count = 0;
    int last = -1;
    bool changed = false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = s[i];
        int m = t->map[c];
        if (m == -1) {
            out[o++] = c;
            last = -1;
            continue;
        }
        count++;
        if (m == -2) {
            changed = true;
            continue;
        }
        if (squeeze && last == m) {
            changed = true;
            continue;
        }
        if (m != c) changed = true;
        out[o++] = (char)m;
        last = m;
    }
    if (t->ret_new) {
        PUSH(sv_pvn(out, o));
    } else {
        if (changed) sv_set_pvn(target, out, o);
        PUSH(sv_iv(count));
    }
    free(out);
    DEC(target);
}

// --- split -------------------------------------------------------------------

static void op_split(Frame *f, int ri, int mode, int ctx) {
    SV *lim = pops();
    SV *str = as_sv(pop());
    Regex *re = NULL;
    SV *pat = NULL;
    if (mode == 1) {
        pat = as_sv(pop());
        size_t pl;
        const char *p = sv_str(pat, &pl);
        if (pl == 1 && p[0] == ' ' && !(pat->f & F_ROK)) mode = 2;
        else if (pl == 1 && p[0] == '^') re = regex_for("^", 1, RXF_M);
        else re = regex_from_sv(pat, "");
    } else if (mode == 0) {
        re = f->p->ptrs[ri];
        if (re->srclen == 1 && re->src[0] == '^') re = regex_for("^", 1, RXF_M);
    }
    int64_t limit = sv_ivval(lim);
    size_t n;
    const char *s0 = sv_str(str, &n);
    char *s = xstrndup(s0, n);
    size_t base = vm.sp;
    size_t pos = 0;
    int64_t nf = 0;
    if (mode == 2) {
        while (pos < n && isspace((unsigned char)s[pos])) pos++;
        re = regex_for("\\s+", 3, 0);
    }
    int nc = 2 * (re->ngroups + 1);
    int64_t *caps = xmalloc(nc * sizeof(int64_t));
    while (pos <= n && (limit <= 0 || nf < limit - 1)) {
        if (!rx_exec(re, s, n, pos, caps, true)) break;
        if (caps[1] == 0 && caps[0] == 0) { // an empty match at the start
            break;
        }
        if (caps[0] >= (int64_t)n && caps[0] == caps[1]) break; // an empty match at the end
        PUSH(sv_pvn(s + pos, caps[0] - pos));
        nf++;
        for (int g = 1; g <= re->ngroups; g++) PUSH(caps[2 * g] >= 0 ? sv_pvn(s + caps[2 * g], caps[2 * g + 1] - caps[2 * g]) : sv_new());
        pos = caps[1];
    }
    PUSH(sv_pvn(s + pos, n - pos));
    nf++;
    if (limit == 0) // trailing empty fields go
        while (vm.sp > base) {
            SV *l = (SV *)vm.stack[vm.sp - 1];
            size_t ll;
            sv_str(l, &ll);
            if (sv_defined(l) && ll) break;
            DEC(pop());
        }
    if (n == 0) drop_to(base); // splitting the empty string gives nothing
    free(caps);
    free(s);
    DEC(lim);
    DEC(str);
    DEC(pat);
    if (ctx != CTX_LIST) {
        size_t cnt = vm.sp - base;
        drop_to(base);
        PUSH(sv_iv(cnt));
    }
}

// --- sprintf -----------------------------------------------------------------

static void fmt_one(Buf *out, const char *spec, size_t sl, char conv, SV *arg) {
    char fmt[64];
    if (sl > 40) sl = 40;
    switch (conv) {
    case 'd': case 'i': case 'u': {
        snprintf(fmt, sizeof fmt, "%%%.*sll%c", (int)sl, spec, conv == 'u' ? 'u' : 'd');
        int64_t iv;
        double nv;
        long long v;
        if (sv_numval(arg, &iv, &nv)) v = iv;
        else if (isnan(nv)) {
            buf_adds(out, "-1");
            return;
        } else if (isinf(nv)) {
            buf_adds(out, nv > 0 ? "-1" : "1");
            return;
        } else
            v = nv >= 9.2e18 ? INT64_MAX : nv <= -9.2e18 ? INT64_MIN : (long long)nv;
        buf_addf(out, fmt, v);
        return;
    }
    case 'o': case 'x': case 'X': {
        snprintf(fmt, sizeof fmt, "%%%.*sll%c", (int)sl, spec, conv);
        buf_addf(out, fmt, (unsigned long long)sv_ivval(arg));
        return;
    }
    case 'b': case 'B': {
        uint64_t v = (uint64_t)sv_ivval(arg);
        char bits[70];
        int k = 0;
        do {
            bits[k++] = '0' + (v & 1);
            v >>= 1;
        } while (v);
        char num[72];
        for (int i = 0; i < k; i++) num[i] = bits[k - 1 - i];
        num[k] = 0;
        // flags and width
        bool left = memchr(spec, '-', sl), zero = false, alt = memchr(spec, '#', sl);
        int width = 0, prec = -1;
        for (size_t i = 0; i < sl; i++) {
            if (spec[i] == '0' && (i == 0 || !isdigit((unsigned char)spec[i - 1])) && width == 0) zero = true;
            else if (isdigit((unsigned char)spec[i])) {
                width = atoi(spec + i);
                while (i + 1 < sl && isdigit((unsigned char)spec[i + 1])) i++;
            } else if (spec[i] == '.') {
                prec = atoi(spec + i + 1);
                break;
            }
        }
        Buf b = {0};
        if (alt && strcmp(num, "0")) buf_adds(&b, conv == 'b' ? "0b" : "0B");
        for (int i = (int)strlen(num); i < prec; i++) buf_addc(&b, '0');
        buf_adds(&b, num);
        int pad = width - (int)b.len;
        if (pad > 0 && !left) {
            for (int i = 0; i < pad; i++) buf_addc(out, zero ? '0' : ' ');
        }
        buf_add(out, b.p, b.len);
        if (pad > 0 && left)
            for (int i = 0; i < pad; i++) buf_addc(out, ' ');
        free(b.p);
        return;
    }
    case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A': {
        snprintf(fmt, sizeof fmt, "%%%.*s%c", (int)sl, spec, conv);
        double v = sv_nvval(arg);
        if (isinf(v) || isnan(v)) {
            char t[16];
            fmt_nv(t, sizeof t, v);
            buf_adds(out, t);
            return;
        }
        buf_addf(out, fmt, v);
        return;
    }
    case 'c': {
        int64_t c = sv_ivval(arg);
        Buf b = {0};
        if (c < 128 && c >= 0) buf_addc(&b, (char)c);
        else add_utf8(&b, (uint32_t)c);
        snprintf(fmt, sizeof fmt, "%%%.*ss", (int)sl, spec);
        buf_addf(out, fmt, b.p ? b.p : "");
        free(b.p);
        return;
    }
    case 's': {
        size_t l;
        const char *p = sv_str(arg, &l);
        // width and precision by hand: the string may hold NUL bytes
        bool left = memchr(spec, '-', sl);
        int width = 0, prec = -1;
        for (size_t i = 0; i < sl; i++) {
            if (spec[i] == '.') {
                prec = atoi(spec + i + 1);
                break;
            }
            if (isdigit((unsigned char)spec[i]) && spec[i] != '0') {
                width = atoi(spec + i);
                while (i + 1 < sl && isdigit((unsigned char)spec[i + 1])) i++;
            }
        }
        bool zero = sl && spec[0] == '0';
        if (prec >= 0 && (size_t)prec < l) l = prec;
        // count UTF-8 characters for the width
        size_t chars = 0;
        for (size_t i = 0; i < l; i++)
            if (((unsigned char)p[i] & 0xC0) != 0x80) chars++;
        int pad = width - (int)chars;
        if (pad > 0 && !left)
            for (int i = 0; i < pad; i++) buf_addc(out, zero ? '0' : ' ');
        buf_add(out, p, l);
        if (pad > 0 && left)
            for (int i = 0; i < pad; i++) buf_addc(out, ' ');
        return;
    }
    }
}

static SV *do_sprintf(SV **args, int n) {
    if (n == 0) return sv_pvn("", 0);
    size_t fl;
    const char *fmt = sv_str(args[0], &fl);
    char *f = xstrndup(fmt, fl);
    Buf out = {0};
    int ai = 1;
    for (size_t i = 0; i < fl; i++) {
        if (f[i] != '%') {
            buf_addc(&out, f[i]);
            continue;
        }
        if (i + 1 < fl && f[i + 1] == '%') {
            buf_addc(&out, '%');
            i++;
            continue;
        }
        size_t st = i + 1, j = st;
        // an explicit argument index: %2$s
        int explicit_idx = 0;
        {
            size_t k = j;
            int v = 0;
            while (k < fl && isdigit((unsigned char)f[k])) v = v * 10 + (f[k++] - '0');
            if (k < fl && f[k] == '$' && k > j) {
                explicit_idx = v;
                j = k + 1;
                st = j;
            }
        }
        Buf spec = {0};
        while (j < fl && strchr("-+ 0#", f[j])) buf_addc(&spec, f[j++]);
        bool vector = false;
        if (j < fl && f[j] == 'v') {
            vector = true;
            j++;
        }
        if (j < fl && f[j] == '*') {
            int w = ai < n ? (int)sv_ivval(args[ai++]) : 0;
            if (w < 0) {
                buf_addc(&spec, '-');
                w = -w;
            }
            buf_addf(&spec, "%d", w);
            j++;
        } else
            while (j < fl && isdigit((unsigned char)f[j])) buf_addc(&spec, f[j++]);
        if (j < fl && f[j] == '.') {
            buf_addc(&spec, '.');
            j++;
            if (j < fl && f[j] == '*') {
                int p = ai < n ? (int)sv_ivval(args[ai++]) : 0;
                buf_addf(&spec, "%d", p < 0 ? 0 : p);
                j++;
            } else
                while (j < fl && isdigit((unsigned char)f[j])) buf_addc(&spec, f[j++]);
        }
        while (j < fl && strchr("hlqLV", f[j])) j++;
        if (j >= fl) {
            buf_add(&out, f + i, fl - i);
            free(spec.p);
            break;
        }
        char conv = f[j];
        if (!strchr("csdiuoxXeEfFgGbBaA", conv)) {
            buf_add(&out, f + i, j - i + 1); // not a conversion: as written
            i = j;
            free(spec.p);
            continue;
        }
        SV *arg;
        SV *empty = NULL;
        if (explicit_idx) arg = explicit_idx < n ? args[explicit_idx] : (empty = sv_new());
        else arg = ai < n ? args[ai++] : (empty = sv_new());
        if (vector) { // %vd: the characters' numbers joined with .
            size_t l;
            const char *p = sv_str(arg, &l);
            for (size_t k = 0; k < l; k++) {
                if (k) buf_addc(&out, '.');
                buf_addf(&out, "%d", (unsigned char)p[k]);
            }
        } else
            fmt_one(&out, spec.p ? spec.p : "", spec.len, conv, arg);
        DEC(empty);
        free(spec.p);
        i = j;
        (void)st;
    }
    free(f);
    SV *r = sv_pvn(out.p ? out.p : "", out.len);
    free(out.p);
    return r;
}

// --- sort --------------------------------------------------------------------

typedef struct SortCtx {
    int mode;
    CV *cmp;
    GV *ga, *gb;
} SortCtx;

static int sort_cmp(SortCtx *c, SV *x, SV *y) {
    if (c->mode && any_overload && (has_overload(x) || has_overload(y))) {
        // $a <=> $b on objects: their own comparison
        SV *r = binop(c->mode <= 2 ? OPB_NCMP : OPB_SCMP, x, y);
        int64_t v = sv_ivval(r);
        DEC(r);
        int k = v < 0 ? -1 : v > 0;
        return c->mode == 2 || c->mode == 4 ? -k : k;
    }
    switch (c->mode) {
    case 1: case 2: {
        int64_t ia, ib;
        double na, nb;
        bool a_int = sv_numval(x, &ia, &na), b_int = sv_numval(y, &ib, &nb);
        int r;
        if (a_int && b_int) r = ia < ib ? -1 : ia > ib;
        else {
            double p = a_int ? (double)ia : na, q = b_int ? (double)ib : nb;
            r = p < q ? -1 : p > q;
        }
        return c->mode == 1 ? r : -r;
    }
    case 3: return sv_cmp_str(x, y);
    case 4: return -sv_cmp_str(x, y);
    }
    if (!c->cmp) return sv_cmp_str(x, y);
    SV *oa = c->ga->sv, *ob = c->gb->sv;
    c->ga->sv = x;
    c->gb->sv = y;
    pushmark();
    call_cv(c->cmp, av_new(), CTX_SCALAR, false);
    SV *r = pops();
    c->ga->sv = oa;
    c->gb->sv = ob;
    int64_t v = sv_ivval(r);
    DEC(r);
    return v < 0 ? -1 : v > 0;
}

static void merge_sort(SortCtx *c, SV **a, SV **tmp, size_t n) {
    if (n < 2) return;
    if (n <= 8) { // insertion sort
        for (size_t i = 1; i < n; i++) {
            SV *v = a[i];
            size_t j = i;
            while (j > 0 && sort_cmp(c, a[j - 1], v) > 0) {
                a[j] = a[j - 1];
                j--;
            }
            a[j] = v;
        }
        return;
    }
    size_t h = n / 2;
    merge_sort(c, a, tmp, h);
    merge_sort(c, a + h, tmp, n - h);
    if (sort_cmp(c, a[h - 1], a[h]) <= 0) return;
    memcpy(tmp, a, h * sizeof(SV *));
    size_t i = 0, j = h, k = 0;
    while (i < h && j < n) a[k++] = sort_cmp(c, tmp[i], a[j]) <= 0 ? tmp[i++] : a[j++];
    while (i < h) a[k++] = tmp[i++];
}

static void op_sort(Frame *f, int flags, int ctx) {
    SortCtx c = {0};
    c.mode = flags & 15;
    SV *cmpsv = NULL;
    if (flags & 16) {
        cmpsv = pops();
        c.cmp = code_of(cmpsv, NULL);
    }
    const char *pkg = f->p->ptrs[flags >> 8];
    c.ga = gv_fetch(pkg, "a", 1, true);
    c.gb = gv_fetch(pkg, "b", 1, true);
    if (c.cmp && c.cmp->pkg && strcmp(c.cmp->pkg, pkg)) {
        c.ga = gv_fetch(c.cmp->pkg, "a", 1, true);
        c.gb = gv_fetch(c.cmp->pkg, "b", 1, true);
    }
    size_t m = popmark();
    size_t n = vm.sp - m;
    SV **a = xmalloc((n + 1) * sizeof(SV *));
    for (size_t i = 0; i < n; i++) {
        Obj *o = vm.stack[m + i];
        a[i] = o->kind == K_SV ? (SV *)o : as_sv(o);
        if (o->kind != K_SV) DEC(o);
    }
    vm.sp = m;
    SV **tmp = xmalloc((n + 1) * sizeof(SV *));
    merge_sort(&c, a, tmp, n);
    free(tmp);
    if (ctx == CTX_LIST)
        for (size_t i = 0; i < n; i++) PUSH(a[i]);
    else {
        for (size_t i = 0; i < n; i++) DEC(a[i]);
        PUSH(sv_iv(n));
    }
    free(a);
    DEC(cmpsv);
}
