// The built-in functions called by OP_FUNC.

static const char *import_pkg; // the package `use` imports into while parsing
static int import_base = -1;   // the frame index of that import call
static uint64_t rng_state = 88172645463325252ull;

static double next_rand(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (double)(rng_state >> 11) / 9007199254740992.0;
}

#define ARG(i) ((i) < n ? (SV *)args[i] : NULL)

static SV *arg_sv(Obj **args, int n, int i) {
    if (i >= n) return NULL;
    Obj *o = args[i];
    return o->kind == K_SV ? (SV *)o : NULL;
}

static SV *str_map(SV *s, int (*fn)(int), bool first_only) {
    size_t l;
    const char *p = sv_str(s, &l);
    SV *r = sv_pvn(p, l);
    if (first_only) {
        if (l) r->pv[0] = (char)fn((unsigned char)r->pv[0]);
    } else
        for (size_t i = 0; i < l; i++) r->pv[i] = (char)fn((unsigned char)r->pv[i]);
    return r;
}

static int64_t utf8_decode(const char *p, size_t l, size_t *used) {
    unsigned char c = p[0];
    if (c < 0x80 || l < 2) {
        *used = 1;
        return c;
    }
    int n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (n == 1 || (size_t)n > l) {
        *used = 1;
        return c;
    }
    int64_t v = c & (0x7F >> n);
    for (int i = 1; i < n; i++) {
        if (((unsigned char)p[i] & 0xC0) != 0x80) {
            *used = 1;
            return c;
        }
        v = (v << 6) | (p[i] & 0x3F);
    }
    *used = n;
    return v;
}

static int64_t oct_value(const char *s) {
    while (isspace((unsigned char)*s)) s++;
    int base = 8;
    if (*s == '0' && (s[1] == 'x' || s[1] == 'X')) base = 16, s += 2;
    else if (*s == '0' && (s[1] == 'b' || s[1] == 'B')) base = 2, s += 2;
    else if (*s == '0' && (s[1] == 'o' || s[1] == 'O')) base = 8, s += 2;
    else if (*s == 'x' || *s == 'X') base = 16, s++;
    else if (*s == 'b' || *s == 'B') base = 2, s++;
    uint64_t v = 0;
    for (; *s; s++) {
        if (*s == '_') continue;
        int d = isdigit((unsigned char)*s) ? *s - '0' : isalpha((unsigned char)*s) ? tolower((unsigned char)*s) - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    return (int64_t)v;
}

static void push_time_list(struct tm *t, int ctx) {
    if (ctx == CTX_LIST) {
        PUSH(sv_iv(t->tm_sec));
        PUSH(sv_iv(t->tm_min));
        PUSH(sv_iv(t->tm_hour));
        PUSH(sv_iv(t->tm_mday));
        PUSH(sv_iv(t->tm_mon));
        PUSH(sv_iv(t->tm_year));
        PUSH(sv_iv(t->tm_wday));
        PUSH(sv_iv(t->tm_yday));
        PUSH(sv_iv(t->tm_isdst > 0));
    } else {
        char buf[64];
        static const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        static const char *mons[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        snprintf(buf, sizeof buf, "%s %s %2d %02d:%02d:%02d %d", days[t->tm_wday % 7], mons[t->tm_mon % 12], t->tm_mday,
                 t->tm_hour, t->tm_min, t->tm_sec, t->tm_year + 1900);
        PUSH(sv_pv(buf));
    }
}

static SV *join_args(Obj **args, int n, int from, const char *sep, size_t sl) {
    SV *r = sv_pvn("", 0);
    for (int i = from; i < n; i++) {
        if (i > from) sv_cat(r, sep, sl);
        SV *v = as_sv(args[i]);
        sv_cat_sv(r, v);
        if ((Obj *)v != args[i]) DEC(v);
    }
    return r;
}

static void do_die(Obj **args, int n) {
    if (n == 1 && args[0]->kind == K_SV && (((SV *)args[0])->f & F_ROK)) die_sv(sv_copy((SV *)args[0]));
    SV *msg = join_args(args, n, 0, "", 0);
    if (msg->len == 0) {
        size_t el;
        const char *e = sv_str(errsv, &el);
        if (el) {
            sv_set_pvn(msg, e, el);
            if (msg->len && msg->pv[msg->len - 1] == '\n') msg->len--;
            sv_cat(msg, "\t...propagated", 14);
        } else
            sv_set_pv(msg, "Died");
    }
    if (msg->len == 0 || msg->pv[msg->len - 1] != '\n') {
        char w[512];
        where(w, sizeof w);
        sv_cat(msg, w, strlen(w));
    }
    die_sv(msg);
}

static SV *do_require(SV *arg, int kind);

static void call_builtin(int id, Obj **args, int n, int ctx) {
    SV *a0 = arg_sv(args, n, 0);
    switch (id) {
    case BI_DEFINED:
        PUSH(bool_sv(a0 && sv_defined(a0)));
        return;
    case BI_REF: {
        if (!a0 || !(a0->f & F_ROK)) {
            PUSH(sv_pvn("", 0));
            return;
        }
        Obj *o = a0->rv;
        PUSH(sv_pv(o->blessed ? o->blessed : reftype_name(o)));
        return;
    }
    case BI_LC: case BI_FC: PUSH(str_map(a0, tolower, false)); return;
    case BI_UC: PUSH(str_map(a0, toupper, false)); return;
    case BI_LCFIRST: PUSH(str_map(a0, tolower, true)); return;
    case BI_UCFIRST: PUSH(str_map(a0, toupper, true)); return;
    case BI_LENGTH: {
        if (!sv_defined(a0)) {
            PUSH(sv_new());
            return;
        }
        size_t l;
        sv_str(a0, &l);
        PUSH(sv_iv(l));
        return;
    }
    case BI_CHR: {
        int64_t c = sv_ivval(a0);
        Buf b = {0};
        if (c >= 0 && c < 256) buf_addc(&b, (char)c);
        else add_utf8(&b, c < 0 ? 0xFFFD : (uint32_t)c);
        PUSH(sv_pvn(b.p, b.len));
        free(b.p);
        return;
    }
    case BI_ORD: {
        size_t l;
        const char *p = sv_str(a0, &l);
        size_t used;
        PUSH(sv_iv(l ? utf8_decode(p, l, &used) : 0));
        return;
    }
    case BI_HEX: {
        const char *s = sv_str(a0, NULL);
        while (isspace((unsigned char)*s)) s++;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        else if (s[0] == 'x' || s[0] == 'X') s++;
        uint64_t v = 0;
        for (; *s; s++) {
            if (*s == '_') continue;
            if (!isxdigit((unsigned char)*s)) break;
            v = v * 16 + hexval(*s);
        }
        PUSH(v > (uint64_t)INT64_MAX ? sv_nv((double)v) : sv_iv((int64_t)v));
        return;
    }
    case BI_OCT: PUSH(sv_iv(oct_value(sv_str(a0, NULL)))); return;
    case BI_ABS: {
        int64_t iv;
        double nv;
        if (sv_numval(a0, &iv, &nv) && iv != INT64_MIN) PUSH(sv_iv(iv < 0 ? -iv : iv));
        else PUSH(sv_nv(fabs(nv)));
        return;
    }
    case BI_INT: {
        int64_t iv;
        double nv;
        if (sv_numval(a0, &iv, &nv)) PUSH(sv_iv(iv));
        else if (isnan(nv) || isinf(nv)) PUSH(sv_nv(nv));
        else {
            double t = trunc(nv);
            PUSH(fabs(t) < 9e18 ? sv_iv((int64_t)t) : sv_nv(t));
        }
        return;
    }
    case BI_SQRT: {
        double v = sv_nvval(a0);
        if (v < 0) die_fmt("Can't take sqrt of %g", v);
        PUSH(sv_nv(sqrt(v)));
        return;
    }
    case BI_SIN: PUSH(sv_nv(sin(sv_nvval(a0)))); return;
    case BI_COS: PUSH(sv_nv(cos(sv_nvval(a0)))); return;
    case BI_EXP: PUSH(sv_nv(exp(sv_nvval(a0)))); return;
    case BI_LOG: {
        double v = sv_nvval(a0);
        if (v <= 0) die_fmt("Can't take log of %g", v);
        PUSH(sv_nv(log(v)));
        return;
    }
    case BI_ATAN2: PUSH(sv_nv(atan2(sv_nvval(a0), sv_nvval(ARG(1))))); return;
    case BI_QUOTEMETA: {
        size_t l;
        const char *p = sv_str(a0, &l);
        Buf b = {0};
        for (size_t i = 0; i < l; i++) {
            if (!is_word(p[i]) && !((unsigned char)p[i] & 0x80)) buf_addc(&b, '\\');
            buf_addc(&b, p[i]);
        }
        PUSH(sv_pvn(b.p ? b.p : "", b.len));
        free(b.p);
        return;
    }
    case BI_CHOMP: case BI_CHOP: {
        SV *rs = gv_fetchs("main::/")->sv;
        int64_t count = 0;
        SV *last = NULL;
        for (int i = 0; i < n; i++) {
            if (args[i]->kind != K_SV) continue;
            SV *s = (SV *)args[i];
            if (!sv_defined(s)) continue;
            size_t l;
            const char *p = sv_str(s, &l);
            if (id == BI_CHOP) {
                if (l) {
                    DEC(last);
                    last = sv_pvn(p + l - 1, 1);
                    sv_set_pvn(s, p, l - 1);
                }
                continue;
            }
            if (rs && !sv_defined(rs)) continue;
            size_t sl = 1;
            const char *sep = rs ? sv_str(rs, &sl) : "\n";
            if (sl == 0) { // paragraph mode: all trailing newlines
                size_t k = l;
                while (k && p[k - 1] == '\n') k--;
                count += l - k;
                if (k != l) sv_set_pvn(s, p, k);
            } else if (l >= sl && !memcmp(p + l - sl, sep, sl)) {
                sv_set_pvn(s, p, l - sl);
                count += sl;
            }
        }
        if (id == BI_CHOP) PUSH(last ? last : sv_pvn("", 0));
        else PUSH(sv_iv(count));
        return;
    }
    case BI_POS: {
        if (a0 && a0->pos >= 0) PUSH(sv_iv(a0->pos));
        else PUSH(sv_new());
        return;
    }
    case BI_KEYS: case BI_VALUES: case BI_EACH: {
        Obj *o = args[0];
        if (o->kind == K_AV) {
            AV *a = (AV *)o;
            if (id == BI_EACH) {
                // the iterator of an array lives in its blessed slot? keep a static
                static AV *ea;
                static size_t ei;
                if (ea != a) {
                    ea = a;
                    ei = 0;
                }
                if (ei < a->len) {
                    PUSH(sv_iv(ei));
                    if (ctx == CTX_LIST) PUSHINC(av_fetch_lv(a, ei));
                    ei++;
                } else
                    ea = NULL;
                return;
            }
            if (ctx != CTX_LIST) {
                PUSH(sv_iv(a->len));
                return;
            }
            for (size_t i = 0; i < a->len; i++) {
                if (id == BI_KEYS) PUSH(sv_iv(i));
                else PUSHINC(av_fetch_lv(a, i));
            }
            return;
        }
        if (o->kind != K_HV) die_fmt("Type of argument to %s must be hash or array", builtin_name(id));
        HV *h = (HV *)o;
        if (id == BI_EACH) {
            while (h->iter < h->ne && !h->e[h->iter].v) h->iter++;
            if (h->iter >= h->ne) {
                h->iter = 0;
                return;
            }
            HEnt *e = &h->e[h->iter++];
            PUSH(sv_pvn(e->k, e->klen));
            if (ctx == CTX_LIST) PUSHINC(e->v);
            return;
        }
        h->iter = 0;
        if (ctx != CTX_LIST) {
            PUSH(sv_iv(h->n));
            return;
        }
        for (size_t i = 0; i < h->ne; i++)
            if (h->e[i].v) {
                if (id == BI_KEYS) PUSH(sv_pvn(h->e[i].k, h->e[i].klen));
                else PUSHINC(h->e[i].v);
            }
        return;
    }
    case BI_SHIFT: case BI_POP: {
        AV *a = (AV *)args[0];
        if (a->kind != K_AV) die_fmt("Not an ARRAY reference");
        SV *v = id == BI_SHIFT ? av_shift(a) : av_pop(a);
        PUSH(v ? v : sv_new());
        return;
    }
    case BI_PUSH: case BI_UNSHIFT: {
        AV *a = (AV *)args[0];
        if (a->kind != K_AV) die_fmt("Not an ARRAY reference");
        if (id == BI_PUSH) {
            av_reserve(a, a->len + n);
            for (int i = 1; i < n; i++) av_push(a, args[i]->kind == K_SV ? sv_copy((SV *)args[i]) : as_sv(args[i]));
        } else if (n > 1) {
            SV **v = xmalloc((n - 1) * sizeof(SV *));
            for (int i = 1; i < n; i++) v[i - 1] = args[i]->kind == K_SV ? sv_copy((SV *)args[i]) : as_sv(args[i]);
            av_unshift(a, v, n - 1);
            free(v);
        }
        PUSH(sv_iv(a->len));
        return;
    }
    case BI_SPLICE: {
        AV *a = (AV *)args[0];
        if (a->kind != K_AV) die_fmt("Not an ARRAY reference");
        int64_t len = a->len;
        int64_t off = n > 1 ? sv_ivval((SV *)args[1]) : 0;
        if (off < 0) off += len;
        if (off < 0) die_fmt("Modification of non-creatable array value attempted");
        if (off > len) off = len;
        int64_t cnt = n > 2 ? sv_ivval((SV *)args[2]) : len - off;
        if (n > 2 && !sv_defined((SV *)args[2])) cnt = len - off;
        if (cnt < 0) cnt = len - off + cnt;
        if (cnt < 0) cnt = 0;
        if (off + cnt > len) cnt = len - off;
        int nins = n > 3 ? n - 3 : 0;
        SV **removed = xmalloc((cnt + 1) * sizeof(SV *));
        for (int64_t i = 0; i < cnt; i++) {
            SV *e = a->a[a->off + off + i];
            removed[i] = e ? e : sv_new();
        }
        SV **ins = xmalloc((nins + 1) * sizeof(SV *));
        for (int i = 0; i < nins; i++) ins[i] = sv_copy(as_sv(args[3 + i]));
        int64_t newlen = len - cnt + nins;
        // rebuild the array
        SV **na = xmalloc((newlen + 1) * sizeof(SV *));
        for (int64_t i = 0; i < off; i++) na[i] = a->a[a->off + i];
        for (int i = 0; i < nins; i++) na[off + i] = ins[i];
        for (int64_t i = off + cnt; i < len; i++) na[i - cnt + nins] = a->a[a->off + i];
        free(a->a);
        a->a = na;
        a->off = 0;
        a->len = newlen;
        a->cap = newlen + 1;
        free(ins);
        if (ctx == CTX_LIST)
            for (int64_t i = 0; i < cnt; i++) PUSH(removed[i]);
        else {
            for (int64_t i = 0; i + 1 < cnt; i++) DEC(removed[i]);
            if (cnt) PUSH(removed[cnt - 1]);
            else PUSH(sv_new());
        }
        free(removed);
        return;
    }
    case BI_JOIN: {
        size_t sl;
        const char *sep = sv_str(a0, &sl);
        char *s = xstrndup(sep, sl);
        PUSH(join_args(args, n, 1, s, sl));
        free(s);
        return;
    }
    case BI_SPRINTF: {
        SV **sa = xmalloc((n + 1) * sizeof(SV *));
        for (int i = 0; i < n; i++) sa[i] = as_sv(args[i]);
        PUSH(do_sprintf(sa, n));
        for (int i = 0; i < n; i++)
            if ((Obj *)sa[i] != args[i]) DEC(sa[i]);
        free(sa);
        return;
    }
    case BI_DIE:
        do_die(args, n);
        return;
    case BI_WARN: {
        SV *msg = join_args(args, n, 0, "", 0);
        if (msg->len == 0) sv_set_pv(msg, "Warning: something's wrong");
        if (msg->pv[msg->len - 1] != '\n') {
            char w[512];
            where(w, sizeof w);
            sv_cat(msg, w, strlen(w));
        }
        print_warning(msg->pv, msg->len);
        DEC(msg);
        PUSH(sv_iv(1));
        return;
    }
    case BI_REVERSE:
        if (ctx == CTX_LIST) {
            for (int i = n - 1; i >= 0; i--) PUSHINC(args[i]);
            return;
        } else {
            SV *s;
            if (n == 0) s = sv_copy(gv_sv(gv_fetchs("main::_")));
            else s = join_args(args, n, 0, "", 0);
            size_t l;
            sv_str(s, &l);
            SV *r = sv_pvn(s->pv, l);
            for (size_t i = 0; i < l / 2; i++) {
                char c = r->pv[i];
                r->pv[i] = r->pv[l - 1 - i];
                r->pv[l - 1 - i] = c;
            }
            DEC(s);
            PUSH(r);
            return;
        }
    case BI_UNLINK: {
        int64_t c = 0;
        for (int i = 0; i < n; i++)
            if (unlink(sv_str(as_sv(args[i]), NULL)) == 0) c++;
            else set_errno_sv(errno);
        PUSH(sv_iv(c));
        return;
    }
    case BI_MKDIR: {
        int r = mkdir(a0 ? sv_str(a0, NULL) : sv_str(gv_sv(gv_fetchs("main::_")), NULL), n > 1 ? (mode_t)sv_ivval((SV *)args[1]) : 0777);
        if (r) set_errno_sv(errno);
        PUSH(bool_sv(r == 0));
        return;
    }
    case BI_RMDIR: {
        int r = rmdir(sv_str(a0, NULL));
        if (r) set_errno_sv(errno);
        PUSH(bool_sv(r == 0));
        return;
    }
    case BI_RENAME: {
        int r = rename(sv_str(a0, NULL), sv_str(ARG(1), NULL));
        if (r) set_errno_sv(errno);
        PUSH(bool_sv(r == 0));
        return;
    }
    case BI_CHDIR: {
        const char *d = a0 && sv_defined(a0) ? sv_str(a0, NULL) : getenv("HOME");
        int r = chdir(d ? d : "/");
        if (r) set_errno_sv(errno);
        PUSH(bool_sv(r == 0));
        return;
    }
    case BI_READLINK: {
        char buf[4096];
        ssize_t r = readlink(sv_str(a0, NULL), buf, sizeof buf);
        PUSH(r >= 0 ? sv_pvn(buf, r) : sv_new());
        return;
    }
    case BI_LINK: PUSH(bool_sv(link(sv_str(a0, NULL), sv_str(ARG(1), NULL)) == 0)); return;
    case BI_SYMLINK: PUSH(bool_sv(symlink(sv_str(a0, NULL), sv_str(ARG(1), NULL)) == 0)); return;
    case BI_CHMOD: case BI_CHOWN: case BI_UTIME: case BI_KILL:
        PUSH(sv_iv(n > 1 ? n - 1 : 0));
        return;
    case BI_UMASK: PUSH(sv_iv(022)); return;
    case BI_TRUNCATE: {
        IO *io = io_of(a0, false);
        int r = io && io->f ? ftruncate(fileno(io->f), sv_ivval(ARG(1))) : truncate(sv_str(a0, NULL), sv_ivval(ARG(1)));
        PUSH(bool_sv(r == 0));
        return;
    }
    case BI_CALLER: {
        int64_t level = a0 ? sv_ivval(a0) : 0;
        int fi = vm.nframe - 1 - (int)level;
        if (import_pkg && fi == import_base) { // caller of import() while parsing
            PUSH(sv_pv(import_pkg));
            if (ctx == CTX_LIST) {
                PUSH(sv_pv(cur_file));
                PUSH(sv_iv(cur_line));
            }
            return;
        }
        if (fi <= 0 || fi >= vm.nframe) {
            if (ctx == CTX_SCALAR) PUSH(sv_new());
            return;
        }
        Frame *f = &vm.frames[fi];
        Frame *caller = &vm.frames[fi - 1];
        PUSH(sv_pv(caller->pkg));
        if (ctx != CTX_LIST) return;
        PUSH(sv_pv(f->callfile ? f->callfile : "-"));
        PUSH(sv_iv(f->line));
        if (a0) {
            PUSH(sv_pv(f->is_eval ? "(eval)" : f->cv && f->cv->name ? f->cv->name : "main::__ANON__"));
            PUSH(sv_iv(1));
            PUSH(f->ctx == CTX_LIST ? sv_iv(1) : f->ctx == CTX_SCALAR ? sv_pvn("", 0) : sv_new());
        }
        return;
    }
    case BI_EXIT:
        perl_exit(a0 ? (int)sv_ivval(a0) : 0);
        return;
    case BI_RAND: {
        double m = a0 ? sv_nvval(a0) : 1;
        if (m == 0) m = 1;
        PUSH(sv_nv(next_rand() * m));
        return;
    }
    case BI_SRAND: {
        uint64_t s = a0 ? (uint64_t)sv_ivval(a0) : (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 16);
        rng_state = s * 2654435761u + 88172645463325252ull;
        if (!rng_state) rng_state = 1;
        PUSH(sv_iv((int64_t)s));
        return;
    }
    case BI_SLEEP: {
        int64_t s = a0 ? sv_ivval(a0) : 0;
        flush_all();
        if (s > 0) sleep((unsigned)s);
        PUSH(sv_iv(s));
        return;
    }
    case BI_TIME: PUSH(sv_iv((int64_t)time(NULL))); return;
    case BI_TIMES: {
        double c = (double)clock() / CLOCKS_PER_SEC;
        PUSH(sv_nv(c));
        if (ctx == CTX_LIST) {
            PUSH(sv_nv(0));
            PUSH(sv_nv(0));
            PUSH(sv_nv(0));
        }
        return;
    }
    case BI_LOCALTIME: case BI_GMTIME: {
        time_t t = a0 && sv_defined(a0) ? (time_t)sv_ivval(a0) : time(NULL);
        struct tm tm;
        if (id == BI_LOCALTIME) localtime_r(&t, &tm);
        else gmtime_r(&t, &tm);
        push_time_list(&tm, ctx);
        return;
    }
    case BI_WANTARRAY: return;
    case BI_FORK: {
        flush_all();
        pid_t p = fork();
        PUSH(p < 0 ? sv_new() : sv_iv(p));
        return;
    }
    case BI_WAIT: {
        int st = 0;
        pid_t p = wait(&st);
        set_child_status(st);
        PUSH(sv_iv(p));
        return;
    }
    case BI_WAITPID: {
        int st = 0;
        pid_t p = waitpid((pid_t)sv_ivval(a0), &st, (int)sv_ivval(ARG(1)));
        if (p > 0) set_child_status(st);
        PUSH(sv_iv(p));
        return;
    }
    case BI_GETPPID: PUSH(sv_iv(getppid())); return;
    case BI_SYSTEM: {
        SV **sa = xmalloc((n + 1) * sizeof(SV *));
        for (int i = 0; i < n; i++) sa[i] = as_sv(args[i]);
        int st = do_system(sa, n, false);
        free(sa);
        PUSH(sv_iv(st));
        return;
    }
    case BI_EXEC: {
        SV **sa = xmalloc((n + 1) * sizeof(SV *));
        for (int i = 0; i < n; i++) sa[i] = as_sv(args[i]);
        do_system(sa, n, true);
        free(sa);
        PUSH(inc((Obj *)sv_no));
        return;
    }
    case BI_INDEX: case BI_RINDEX: {
        size_t hl, nl;
        const char *h = sv_str(a0, &hl);
        char *hs = xstrndup(h, hl);
        const char *nd = sv_str(ARG(1), &nl);
        int64_t res = -1;
        if (id == BI_INDEX) {
            int64_t pos = n > 2 ? sv_ivval((SV *)args[2]) : 0;
            if (pos < 0) pos = 0;
            for (int64_t i = pos; i + (int64_t)nl <= (int64_t)hl; i++)
                if (!memcmp(hs + i, nd, nl)) {
                    res = i;
                    break;
                }
            if (res < 0 && nl == 0) res = pos > (int64_t)hl ? (int64_t)hl : pos;
        } else {
            int64_t pos = n > 2 ? sv_ivval((SV *)args[2]) : (int64_t)hl;
            if (pos > (int64_t)hl - (int64_t)nl) pos = (int64_t)hl - (int64_t)nl;
            for (int64_t i = pos; i >= 0; i--)
                if (!memcmp(hs + i, nd, nl)) {
                    res = i;
                    break;
                }
        }
        free(hs);
        PUSH(sv_iv(res));
        return;
    }
    case BI_SUBSTR: {
        SV *s = a0;
        size_t l;
        const char *p = sv_str(s, &l);
        int64_t off = sv_ivval(ARG(1));
        if (off < 0) off += l;
        if (off < 0 || off > (int64_t)l) {
            if (n > 3) die_fmt("substr outside of string");
            PUSH(sv_new());
            return;
        }
        int64_t len = n > 2 && sv_defined((SV *)args[2]) ? sv_ivval((SV *)args[2]) : (int64_t)l - off;
        if (len < 0) len = (int64_t)l - off + len;
        if (len < 0) len = 0;
        if (off + len > (int64_t)l) len = (int64_t)l - off;
        SV *r = sv_pvn(p + off, len);
        if (n > 3) {
            size_t rl;
            const char *rp = sv_str((SV *)args[3], &rl);
            Buf b = {0};
            buf_add(&b, p, off);
            buf_add(&b, rp, rl);
            buf_add(&b, p + off + len, l - off - len);
            sv_set_pvn(s, b.p ? b.p : "", b.len);
            free(b.p);
        }
        PUSH(r);
        return;
    }
    case BI_BLESS: {
        if (!a0 || !(a0->f & F_ROK)) die_fmt("Can't bless non-reference value");
        SV *c = ARG(1);
        const char *cls = "main";
        if (c) {
            if ((c->f & F_ROK) && c->rv->blessed) cls = c->rv->blessed;
            else cls = sv_str(c, NULL);
        }
        if (!*cls) cls = "main";
        a0->rv->blessed = intern(cls);
        PUSHINC(a0);
        return;
    }
    case BI_OPEN: {
        SV **sa = xmalloc((n + 1) * sizeof(SV *));
        for (int i = 1; i < n; i++) sa[i - 1] = as_sv(args[i]);
        bool ok = do_open(a0, sa, n - 1);
        free(sa);
        PUSH(bool_sv(ok));
        return;
    }
    case BI_CLOSE: {
        IO *io = a0 ? io_of(a0, false) : selected_out;
        PUSH(bool_sv(do_close(io)));
        return;
    }
    case BI_BINMODE: PUSH(bool_sv(true)); return;
    case BI_FILENO: {
        IO *io = io_of(a0, false);
        PUSH(io && io->f ? sv_iv(fileno(io->f)) : sv_new());
        return;
    }
    case BI_EOF: {
        IO *io = a0 ? io_of(a0, false) : gv_argv_fh->io ? gv_argv_fh->io : gv_io(gv_stdin);
        if (io && io == gv_argv_fh->io) {
            argv_start(io);
            bool e = io_eof(io);
            while (e && argv_next_file(io)) e = io_eof(io);
            PUSH(bool_sv(e));
            return;
        }
        PUSH(bool_sv(!io || io_eof(io)));
        return;
    }
    case BI_GETC: {
        IO *io = a0 ? io_of(a0, true) : gv_io(gv_stdin);
        int c = io_getc(io);
        PUSH(c == EOF ? sv_new() : sv_pvn((char[]){(char)c}, 1));
        return;
    }
    case BI_READLINE: {
        PUSHINC(a0);
        op_readline(ctx);
        return;
    }
    case BI_SEEK: {
        IO *io = io_of(a0, true);
        bool ok = false;
        if (io->mem) {
            int64_t p = sv_ivval(ARG(1));
            int wh = (int)sv_ivval(ARG(2));
            int64_t np = wh == 0 ? p : wh == 1 ? (int64_t)io->mempos + p : (int64_t)io->memlen + p;
            if (np >= 0 && (size_t)np <= io->memlen) io->mempos = np, ok = true;
        } else if (io->f)
            ok = fseek(io->f, (long)sv_ivval(ARG(1)), (int)sv_ivval(ARG(2))) == 0;
        io->eof_seen = false;
        PUSH(bool_sv(ok));
        return;
    }
    case BI_TELL: {
        IO *io = a0 ? io_of(a0, true) : NULL;
        PUSH(sv_iv(!io ? -1 : io->mem ? (int64_t)io->mempos : io->f ? ftell(io->f) : -1));
        return;
    }
    case BI_READ: case BI_SYSREAD: {
        IO *io = io_of(a0, true);
        SV *buf = ARG(1);
        int64_t len = sv_ivval(ARG(2));
        int64_t off = n > 3 ? sv_ivval((SV *)args[3]) : 0;
        char *tmp = xmalloc(len + 1);
        size_t got = 0;
        if (io->mem) {
            while ((int64_t)got < len && io->mempos < io->memlen) tmp[got++] = io->mem[io->mempos++];
        } else if (io->f)
            got = fread(tmp, 1, len, io->f);
        size_t bl;
        const char *bp = sv_str(buf, &bl);
        Buf b = {0};
        buf_add(&b, bp, (size_t)off < bl ? (size_t)off : bl);
        while ((int64_t)b.len < off) buf_addc(&b, 0);
        buf_add(&b, tmp, got);
        sv_set_pvn(buf, b.p ? b.p : "", b.len);
        free(b.p);
        free(tmp);
        PUSH(sv_iv(got));
        return;
    }
    case BI_SYSWRITE: {
        IO *io = io_of(a0, true);
        size_t l;
        const char *p = sv_str(ARG(1), &l);
        if (n > 2 && (size_t)sv_ivval((SV *)args[2]) < l) l = sv_ivval((SV *)args[2]);
        if (io->f) fflush(io->f);
        bool ok = io_write(io, p, l);
        if (io->f) fflush(io->f);
        PUSH(ok ? sv_iv(l) : sv_new());
        return;
    }
    case BI_SELECT: {
        if (n >= 4) { // select(undef, undef, undef, $seconds)
            double t = sv_nvval((SV *)args[3]);
            flush_all();
            if (t > 0) usleep((useconds_t)(t * 1e6));
            PUSH(sv_iv(0));
            return;
        }
        IO *prev = selected_out ? selected_out : gv_io(gv_stdout);
        SV *ret = sv_rv((Obj *)prev);
        if (n == 1) {
            IO *io = io_of(a0, true);
            selected_out = io;
        }
        PUSH(ret);
        return;
    }
    case BI_OPENDIR: {
        SV *target = a0;
        DIR *d = opendir(sv_str(ARG(1), NULL));
        if (!d) {
            set_errno_sv(errno);
            PUSH(inc((Obj *)sv_no));
            return;
        }
        IO *io;
        if ((target->f & F_ROK) && target->rv->kind == K_IO) io = (IO *)target->rv;
        else {
            io = io_new();
            sv_set_rv(target, (Obj *)io);
            DEC(io);
        }
        if (io->dir) closedir(io->dir);
        io->dir = d;
        PUSH(bool_sv(true));
        return;
    }
    case BI_READDIR: {
        IO *io = io_of(a0, true);
        if (!io->dir) {
            if (ctx == CTX_SCALAR) PUSH(sv_new());
            return;
        }
        struct dirent *e;
        if (ctx == CTX_LIST) {
            while ((e = readdir(io->dir))) PUSH(sv_pv(e->d_name));
            return;
        }
        e = readdir(io->dir);
        PUSH(e ? sv_pv(e->d_name) : sv_new());
        return;
    }
    case BI_CLOSEDIR: {
        IO *io = io_of(a0, true);
        if (io->dir) closedir(io->dir);
        io->dir = NULL;
        PUSH(bool_sv(true));
        return;
    }
    case BI_REWINDDIR: {
        IO *io = io_of(a0, true);
        if (io->dir) rewinddir(io->dir);
        PUSH(bool_sv(true));
        return;
    }
    case BI_STAT: case BI_LSTAT: {
        struct stat st;
        IO *io = a0 && (a0->f & F_ROK) ? io_of(a0, false) : NULL;
        int r = io && io->f ? fstat(fileno(io->f), &st) : stat(sv_str(a0, NULL), &st);
        if (r) {
            if (ctx == CTX_SCALAR) PUSH(inc((Obj *)sv_no));
            return;
        }
        if (ctx != CTX_LIST) {
            PUSH(bool_sv(true));
            return;
        }
        PUSH(sv_iv(st.st_dev));
        PUSH(sv_iv(st.st_ino));
        PUSH(sv_iv(st.st_mode));
        PUSH(sv_iv(st.st_nlink));
        PUSH(sv_iv(st.st_uid));
        PUSH(sv_iv(st.st_gid));
        PUSH(sv_iv(0));
        PUSH(sv_iv(st.st_size));
        PUSH(sv_iv(st.st_atime));
        PUSH(sv_iv(st.st_mtime));
        PUSH(sv_iv(st.st_ctime));
        PUSH(sv_iv(4096));
        PUSH(sv_iv((st.st_size + 511) / 512));
        return;
    }
    case BI_GLOB: {
        AV *out = av_new();
        const char *pat = sv_str(a0, NULL);
        // several patterns separated by blanks
        char *copy = xstrdup(pat);
        for (char *t = strtok(copy, " \t"); t; t = strtok(NULL, " \t")) glob_expand(t, out);
        free(copy);
        if (ctx == CTX_LIST)
            for (size_t i = 0; i < out->len; i++) PUSHINC(out->a[out->off + i]);
        else
            PUSH(out->len ? sv_copy(out->a[out->off]) : sv_new());
        DEC(out);
        return;
    }
    case BI_REQUIRE: {
        int kind = n > 1 ? (int)sv_ivval((SV *)args[1]) : 0;
        PUSH(do_require(a0, kind));
        return;
    }
    case BI_LOCK: case BI_ALARM:
        PUSH(sv_iv(0));
        return;
    case BI_VEC: {
        size_t l;
        const char *p = sv_str(a0, &l);
        int64_t off = sv_ivval(ARG(1)), bits = sv_ivval(ARG(2));
        int64_t v = 0;
        if (bits == 8 && off >= 0 && (size_t)off < l) v = (unsigned char)p[off];
        else if (bits == 1 && off >= 0 && (size_t)(off / 8) < l) v = (p[off / 8] >> (off % 8)) & 1;
        PUSH(sv_iv(v));
        return;
    }
    case BI_PACK: case BI_UNPACK: {
        // a small part of pack/unpack: A a Z N n V v C c H w U
        if (id == BI_PACK) {
            const char *t = sv_str(a0, NULL);
            Buf b = {0};
            int ai = 1;
            for (; *t; t++) {
                char c = *t;
                if (isspace((unsigned char)c)) continue;
                int cnt = 1;
                bool star = false;
                if (t[1] == '*') star = true, t++;
                else if (isdigit((unsigned char)t[1])) {
                    cnt = atoi(t + 1);
                    while (isdigit((unsigned char)t[1])) t++;
                }
                if (c == 'A' || c == 'a' || c == 'Z') {
                    size_t l;
                    const char *s = ai < n ? sv_str(as_sv(args[ai++]), &l) : (l = 0, "");
                    size_t w = star ? l + (c == 'Z') : (size_t)cnt;
                    for (size_t i = 0; i < w; i++) buf_addc(&b, i < l ? s[i] : (c == 'A' ? ' ' : 0));
                    continue;
                }
                if (c == 'H' || c == 'h') {
                    size_t l;
                    const char *s = ai < n ? sv_str(as_sv(args[ai++]), &l) : (l = 0, "");
                    size_t w = star ? l : (size_t)cnt;
                    for (size_t i = 0; i < w; i += 2) {
                        int hi = i < l ? hexval(s[i]) : 0, lo = i + 1 < l ? hexval(s[i + 1]) : 0;
                        buf_addc(&b, (char)(c == 'H' ? (hi << 4 | lo) : (lo << 4 | hi)));
                    }
                    continue;
                }
                int reps = star ? n - ai : cnt;
                for (int r = 0; r < reps; r++) {
                    int64_t v = ai < n ? sv_ivval(as_sv(args[ai++])) : 0;
                    switch (c) {
                    case 'C': case 'c': buf_addc(&b, (char)v); break;
                    case 'U': add_utf8(&b, (uint32_t)v); break;
                    case 'n': buf_addc(&b, (char)(v >> 8)); buf_addc(&b, (char)v); break;
                    case 'v': buf_addc(&b, (char)v); buf_addc(&b, (char)(v >> 8)); break;
                    case 'N':
                        for (int k = 3; k >= 0; k--) buf_addc(&b, (char)(v >> (8 * k)));
                        break;
                    case 'V': case 'L': case 'l':
                        for (int k = 0; k < 4; k++) buf_addc(&b, (char)(v >> (8 * k)));
                        break;
                    case 'Q': case 'q':
                        for (int k = 0; k < 8; k++) buf_addc(&b, (char)(v >> (8 * k)));
                        break;
                    case 'x': buf_addc(&b, 0); ai--; break;
                    default: break;
                    }
                }
            }
            PUSH(sv_pvn(b.p ? b.p : "", b.len));
            free(b.p);
            return;
        }
        const char *t = sv_str(a0, NULL);
        char *tmpl = xstrdup(t);
        size_t l;
        const char *s0 = n > 1 ? sv_str(as_sv(args[1]), &l) : sv_str(gv_sv(gv_fetchs("main::_")), &l);
        char *s = xstrndup(s0, l);
        size_t p = 0;
        for (char *q = tmpl; *q; q++) {
            char c = *q;
            if (isspace((unsigned char)c)) continue;
            int cnt = 1;
            bool star = false;
            if (q[1] == '*') star = true, q++;
            else if (isdigit((unsigned char)q[1])) {
                cnt = atoi(q + 1);
                while (isdigit((unsigned char)q[1])) q++;
            }
            if (c == 'A' || c == 'a' || c == 'Z') {
                size_t w = star ? l - p : (size_t)cnt;
                if (p + w > l) w = l - p;
                size_t e = w;
                if (c == 'A') while (e && (s[p + e - 1] == ' ' || s[p + e - 1] == 0)) e--;
                if (c == 'Z') {
                    size_t z = 0;
                    while (z < w && s[p + z]) z++;
                    e = z;
                }
                PUSH(sv_pvn(s + p, e));
                p += w;
                continue;
            }
            if (c == 'H' || c == 'h') {
                size_t w = star ? (l - p) * 2 : (size_t)cnt;
                Buf b = {0};
                for (size_t i = 0; i < w && p + i / 2 < l; i++) {
                    unsigned char byte = s[p + i / 2];
                    int nib = (c == 'H') == (i % 2 == 0) ? byte >> 4 : byte & 15;
                    buf_addc(&b, "0123456789abcdef"[nib]);
                }
                p += (w + 1) / 2;
                PUSH(sv_pvn(b.p ? b.p : "", b.len));
                free(b.p);
                continue;
            }
            int size = c == 'C' || c == 'c' ? 1 : c == 'n' || c == 'v' ? 2 : c == 'Q' || c == 'q' ? 8 : c == 'U' ? 1 : 4;
            int reps = star ? (int)((l - p) / size) : cnt;
            for (int r = 0; r < reps && p < l; r++) {
                int64_t v = 0;
                unsigned char *u = (unsigned char *)s + p;
                switch (c) {
                case 'C': v = u[0]; p++; break;
                case 'c': v = (signed char)u[0]; p++; break;
                case 'U': {
                    size_t used;
                    v = utf8_decode(s + p, l - p, &used);
                    p += used;
                    break;
                }
                case 'n': v = p + 2 <= l ? u[0] << 8 | u[1] : 0; p += 2; break;
                case 'v': v = p + 2 <= l ? u[1] << 8 | u[0] : 0; p += 2; break;
                case 'N': v = p + 4 <= l ? (int64_t)u[0] << 24 | u[1] << 16 | u[2] << 8 | u[3] : 0; p += 4; break;
                case 'V': case 'L': case 'l': v = p + 4 <= l ? (int64_t)u[3] << 24 | u[2] << 16 | u[1] << 8 | u[0] : 0; p += 4; break;
                case 'Q': case 'q':
                    for (int k = 7; k >= 0; k--) v = v << 8 | (p + k < l ? u[k] : 0);
                    p += 8;
                    break;
                case 'x': p++; continue;
                default: p++; continue;
                }
                PUSH(sv_iv(v));
            }
        }
        free(tmpl);
        free(s);
        if (ctx != CTX_LIST && vm.sp) {
            // the first value in scalar context
        }
        return;
    }
    }
    die_fmt("%s is not implemented", builtin_name(id));
}

// --- require, do FILE, eval STRING -------------------------------------------

static Proto *compile_source(const char *src, size_t len, const char *file, const char *pkg, bool want_value, FuncState *outer, Lexer *out_lexer);

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[8192];
    size_t r;
    while ((r = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, r);
    fclose(f);
    *len = b.len;
    return b.p ? b.p : xstrdup("");
}

static bool builtin_module(const char *rel); // modules.c

static void setup_data_handle(Lexer *L, const char *pkg) {
    if (!L->has_data) return;
    char full[512];
    snprintf(full, sizeof full, "%s::DATA", pkg);
    IO *io = gv_io(gv_fetchs(full));
    free(io->mem);
    io->mem = xstrndup(L->src + L->data_pos, L->len - L->data_pos);
    io->memlen = L->len - L->data_pos;
    io->mempos = 0;
    io->in = true;
    free(io->name);
    io->name = xstrdup("DATA");
}

static SV *do_require(SV *arg, int kind) {
    if (!arg) arg = gv_sv(gv_fetchs("main::_"));
    // require VERSION
    if (kind == 0 && ((arg->f & (F_IOK | F_NOK)) && !(arg->f & F_POK))) return sv_iv(1);
    const char *name = sv_str(arg, NULL);
    if (kind == 0 && name[0] == 'v' && isdigit((unsigned char)name[1])) return sv_iv(1);
    char rel[1024];
    if (kind == 1) {
        // Foo::Bar -> Foo/Bar.pm
        size_t j = 0;
        for (const char *p = name; *p && j < sizeof rel - 4; p++) {
            if (p[0] == ':' && p[1] == ':') {
                rel[j++] = '/';
                p++;
            } else
                rel[j++] = *p;
        }
        rel[j] = 0;
        strcat(rel, ".pm");
    } else
        snprintf(rel, sizeof rel, "%s", name);
    HV *inc_hv = global_hv("main::INC");
    if (kind != 2 && hv_fetchs(inc_hv, rel)) return sv_iv(1);
    if (kind != 2 && builtin_module(rel)) {
        hv_stores(inc_hv, rel, sv_pv("(built in)"));
        return sv_iv(1);
    }
    // find the file
    char path[2048] = "";
    bool found = false;
    if (rel[0] == '/' || !strncmp(rel, "./", 2) || !strncmp(rel, "../", 3) || kind == 2) {
        snprintf(path, sizeof path, "%s", rel);
        struct stat st;
        found = stat(path, &st) == 0;
        if (!found && kind == 2 && rel[0] != '/') {
            // do FILE searches @INC too
        } else if (!found && kind == 2) {
            set_errno_sv(ENOENT);
            return sv_new();
        }
    }
    AV *inc_av = global_av("main::INC");
    if (!found)
        for (size_t i = 0; i < inc_av->len && !found; i++) {
            SV *d = inc_av->a[inc_av->off + i];
            if (!d) continue;
            snprintf(path, sizeof path, "%s/%s", sv_str(d, NULL), rel);
            struct stat st;
            found = stat(path, &st) == 0 && S_ISREG(st.st_mode);
        }
    if (!found) {
        if (kind == 2) {
            set_errno_sv(ENOENT);
            return sv_new();
        }
        Buf b = {0};
        buf_addf(&b, "Can't locate %s in @INC", rel);
        if (kind == 1) buf_addf(&b, " (you may need to install the %s module)", name);
        buf_adds(&b, " (@INC entries checked:");
        for (size_t i = 0; i < inc_av->len; i++) buf_addf(&b, " %s", sv_str(inc_av->a[inc_av->off + i], NULL));
        buf_adds(&b, ")");
        char *m = xstrndup(b.p, b.len);
        free(b.p);
        die_fmt("%s", m);
    }
    size_t len;
    char *src = read_file(path, &len);
    if (!src) die_fmt("Can't read %s: %s", path, strerror(errno));
    if (kind != 2) hv_stores(inc_hv, rel, sv_pv(path));
    Lexer L;
    Proto *p = compile_source(src, len, intern(path), "main", true, NULL, &L);
    const char *saved = import_pkg;
    import_pkg = NULL;
    SV *r = run_main(p, CTX_SCALAR);
    import_pkg = saved;
    if (kind != 2 && !sv_true(r)) {
        hv_delete(inc_hv, rel, strlen(rel));
        die_fmt("%s did not return a true value", rel);
    }
    return r;
}

static int eval_count;

static void op_eval_str(Frame *f, int ctx, EvalScope *sc) {
    const char *pkg = sc->pkg;
    SV *code = as_sv(pop());
    size_t len;
    const char *s = sv_str(code, &len);
    char *src = xstrndup(s, len);
    DEC(code);
    char name[64];
    snprintf(name, sizeof name, "(eval %d)", ++eval_count);
    eval_push(vm.nframe, ctx);
    // the caller's lexicals, as an enclosing scope
    FuncState outer;
    memset(&outer, 0, sizeof outer);
    outer.p = f->p;
    outer.v = sc->v;
    outer.nv = sc->nv;
    outer.capv = sc->nv;
    outer.pkg = pkg;
    Proto *p = compile_source(src, len, intern(name), pkg, true, &outer, NULL);
    CV *cv = make_closure(p, f);
    cv->name = "(eval)";
    if (!f->args) f->args = av_new();
    INC(f->args);
    Frame *nf = frame_push(p, cv, f->args, ctx);
    nf->is_eval = true;
    nf->pkg = pkg;
}
