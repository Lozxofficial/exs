// Files: handles, print, readline, open, directories, file tests, commands.

static GV *gv_stdin, *gv_stdout, *gv_stderr, *gv_argv_fh;
static IO *selected_out; // select(FH)

static IO *gv_io(GV *g) {
    if (!g->io) {
        g->io = io_new();
        g->io->name = xstrdup(g->base);
    }
    return g->io;
}

static SV *fh_ref(GV *g) {
    IO *io = gv_io(g);
    return sv_rv((Obj *)io);
}

// the handle an argument stands for: a reference, a glob, or a name
static IO *io_of(SV *s, bool required) {
    if (!s) return NULL;
    if (s->f & F_ROK) {
        Obj *o = s->rv;
        if (o->kind == K_IO) return (IO *)o;
        if (o->kind == K_HV && o->blessed) { // an object holding a handle: {fh => ...}
            SV *in = hv_fetchs((HV *)o, "fh");
            if (in) return io_of(in, required);
        }
        if (o->kind == K_SV) return io_of((SV *)o, required);
        if (required) die_fmt("Not a GLOB reference");
        return NULL;
    }
    if (!sv_defined(s)) {
        if (required) die_fmt("Can't use an undefined value as filehandle reference");
        return NULL;
    }
    const char *name = sv_str(s, NULL);
    if (name[0] == '*') name++;
    if (!strncmp(name, "main::", 6)) name += 6;
    Frame *f = cur_frame();
    GV *g = gv_fetch(f ? f->pkg : "main", name, strlen(name), false);
    if (!g) g = gv_fetch("main", name, strlen(name), false);
    if (g && g->io) return g->io;
    if (required) die_fmt("Bad filehandle: %s", name);
    return NULL;
}

static void flush_all(void) {
    fflush(stdout);
    fflush(stderr);
    for (size_t i = 0; i < gv_cap; i++) {
        GV *g = gv_tab[i];
        if (g && g->io && g->io->f && g->io->out) fflush(g->io->f);
    }
}

static void env_sync(void) {
    // %ENV -> the environment, before running a program
    HV *env = global_hv("main::ENV");
    for (size_t i = 0; i < env->ne; i++)
        if (env->e[i].v) setenv(env->e[i].k, sv_str(env->e[i].v, NULL), 1);
}

static void set_errno_sv(int e) {
    SV *s = global_sv("main::!");
    sv_set_pv(s, e ? strerror(e) : "");
    s->iv = e;
    s->f |= F_IOK; // a dualvar: the message and the number
}

static void set_child_status(int st) {
    sv_set_iv(global_sv("main::?"), st);
}

// --- writing -----------------------------------------------------------------

static bool io_write(IO *io, const char *p, size_t n) {
    if (io->memsv) {
        sv_cat(io->memsv, p, n);
        return true;
    }
    if (!io->f) {
        return false;
    }
    return fwrite(p, 1, n, io->f) == n;
}

static bool autoflush_on(void) {
    GV *g = gv_lookup("main::|", 7, false);
    return g && g->sv && sv_true(g->sv);
}

static void op_print(int kind) {
    size_t m = popmark();
    SV *fhs = (SV *)vm.stack[m];
    IO *io = sv_defined(fhs) ? io_of(fhs, true) : (selected_out ? selected_out : gv_io(gv_stdout));
    size_t first = m + 1, n = vm.sp - first;
    bool ok;
    if (!io->out && !io->memsv && io->f == NULL) {
        warn_fmt("print() on closed filehandle %s", io->name ? io->name : "");
        drop_to(m);
        PUSH(sv_iv(0));
        return;
    }
    if (kind == BI_PRINTF) {
        SV **args = xmalloc((n + 1) * sizeof(SV *));
        for (size_t i = 0; i < n; i++) args[i] = as_sv(vm.stack[first + i]);
        SV *s = do_sprintf(args, (int)n);
        for (size_t i = 0; i < n; i++)
            if ((Obj *)args[i] != vm.stack[first + i]) DEC(args[i]);
        free(args);
        ok = io_write(io, s->pv ? s->pv : "", s->len);
        DEC(s);
    } else {
        SV *ofs = gv_fetchs("main::,")->sv, *ors = gv_fetchs("main::\\")->sv;
        Buf b = {0};
        size_t sl = 0;
        const char *sep = ofs && sv_defined(ofs) ? sv_str(ofs, &sl) : NULL;
        for (size_t i = 0; i < n; i++) {
            if (i && sep) buf_add(&b, sep, sl);
            SV *v = as_sv(vm.stack[first + i]);
            size_t l;
            const char *p = sv_str(v, &l);
            buf_add(&b, p, l);
            if ((Obj *)v != vm.stack[first + i]) DEC(v);
        }
        if (kind == BI_SAY) buf_addc(&b, '\n');
        if (ors && sv_defined(ors)) {
            size_t l;
            const char *p = sv_str(ors, &l);
            buf_add(&b, p, l);
        }
        ok = io_write(io, b.p ? b.p : "", b.len);
        free(b.p);
    }
    if (io->f && (io->f == stdout ? autoflush_on() : io->f == stderr)) fflush(io->f);
    drop_to(m);
    PUSH(bool_sv(ok));
}

// --- reading -----------------------------------------------------------------

static int io_getc(IO *io) {
    if (io->mem) {
        if (io->mempos >= io->memlen) return EOF;
        return (unsigned char)io->mem[io->mempos++];
    }
    if (!io->f) return EOF;
    if (io->f == stdin) fflush(stdout);
    return fgetc(io->f);
}

static bool argv_next_file(IO *io);

// reads one record (up to $/); NULL at the end
static SV *io_readline(IO *io) {
    SV *rs = gv_fetchs("main::/")->sv;
    const char *sep = "\n";
    size_t sl = 1;
    bool slurp = false, para = false;
    if (rs && !sv_defined(rs)) slurp = true;
    else if (rs) {
        sep = sv_str(rs, &sl);
        if (sl == 0) para = true;
    }
    for (;;) {
        Buf b = {0};
        int c;
        if (para) { // paragraph mode: skip blank lines, read up to \n\n
            while ((c = io_getc(io)) == '\n') {
            }
            if (c != EOF) buf_addc(&b, (char)c);
            int nl = 0;
            while (c != EOF && (c = io_getc(io)) != EOF) {
                if (c == '\n') {
                    nl++;
                    if (nl == 2) {
                        buf_addc(&b, '\n');
                        // squeeze further newlines
                        int d;
                        while ((d = io_getc(io)) == '\n') {
                        }
                        if (d != EOF) {
                            if (io->mem) io->mempos--;
                            else ungetc(d, io->f);
                        }
                        break;
                    }
                } else {
                    if (nl == 1) buf_addc(&b, '\n');
                    nl = 0;
                }
                if (c != '\n') buf_addc(&b, (char)c);
            }
        } else if (slurp) {
            while ((c = io_getc(io)) != EOF) buf_addc(&b, (char)c);
        } else if (sl == 1 && io->f && !io->mem) {
            if (io->f == stdin) fflush(stdout);
            char *line = NULL;
            size_t cap = 0;
            ssize_t r = getdelim(&line, &cap, (unsigned char)sep[0], io->f);
            if (r > 0) {
                b.p = line;
                b.len = r;
                b.cap = cap;
            } else
                free(line);
        } else {
            while ((c = io_getc(io)) != EOF) {
                buf_addc(&b, (char)c);
                if (b.len >= sl && !memcmp(b.p + b.len - sl, sep, sl)) break;
            }
        }
        if (b.len == 0) {
            free(b.p);
            io->eof_seen = true;
            if (io == gv_argv_fh->io && argv_next_file(io)) continue;
            return NULL;
        }
        io->lines++;
        SV *dot = global_sv("main::.");
        sv_set_iv(dot, io->lines);
        last_read_name = io->name;
        SV *s = sv_pvn(b.p, b.len);
        free(b.p);
        return s;
    }
}

// <> and <ARGV>: the files named in @ARGV, one after another, or STDIN
static bool argv_next_file(IO *io) {
    AV *argv = global_av("main::ARGV");
    while (argv->len) {
        SV *name = av_shift(argv);
        const char *fn = sv_str(name, NULL);
        if (io->f && !io->is_std) fclose(io->f);
        io->f = NULL;
        io->is_std = false;
        if (!strcmp(fn, "-")) {
            io->f = stdin;
            io->is_std = true;
        } else
            io->f = fopen(fn, "r");
        sv_set(global_sv("main::ARGV"), name);
        if (!io->f) {
            warn_fmt("Can't open %s: %s", fn, strerror(errno));
            DEC(name);
            continue;
        }
        free(io->name);
        io->name = xstrdup("ARGV");
        io->in = true;
        io->eof_seen = false;
        DEC(name);
        return true;
    }
    return false;
}

static void argv_start(IO *io) {
    if (io->f || io->eof_seen) return;
    AV *argv = global_av("main::ARGV");
    if (argv->len) argv_next_file(io);
    else {
        io->f = stdin;
        io->is_std = true;
        io->in = true;
        sv_set_pv(global_sv("main::ARGV"), "-");
    }
}

static void op_readline(int ctx) {
    SV *fh = as_sv(pop());
    IO *io;
    if (!(fh->f & F_ROK) && sv_defined(fh) && !strcmp(sv_str(fh, NULL), "STDIN"))
        io = gv_io(gv_stdin);
    else
        io = io_of(fh, true);
    if (io == gv_argv_fh->io) argv_start(io);
    DEC(fh);
    if (ctx == CTX_LIST) {
        SV *l;
        while ((l = io_readline(io))) PUSH(l);
        return;
    }
    SV *l = io_readline(io);
    PUSH(l ? l : sv_new());
}

static bool io_eof(IO *io) {
    if (io->mem) return io->mempos >= io->memlen;
    if (!io->f) return true;
    if (io->f == stdin) fflush(stdout);
    int c = fgetc(io->f);
    if (c == EOF) return true;
    ungetc(c, io->f);
    return false;
}

// --- opening -----------------------------------------------------------------

static FILE *spawn_pipe(const char *cmd, char *const *argv, bool reading, pid_t *pid) {
    int fds[2];
    if (pipe(fds) < 0) return NULL;
    fflush(stdout);
    fflush(stderr);
    env_sync();
    pid_t p = fork();
    if (p < 0) {
        close(fds[0]);
        close(fds[1]);
        return NULL;
    }
    if (p == 0) {
        if (reading) dup2(fds[1], 1);
        else dup2(fds[0], 0);
        close(fds[0]);
        close(fds[1]);
        if (argv) execvp(argv[0], argv);
        else execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    *pid = p;
    if (reading) {
        close(fds[1]);
        return fdopen(fds[0], "r");
    }
    close(fds[0]);
    return fdopen(fds[1], "w");
}

static bool do_open(SV *target, SV **args, int n) {
    // target: a handle reference or an undefined scalar to receive one
    IO *io = NULL;
    if ((target->f & F_ROK) && target->rv->kind == K_IO)
        io = (IO *)target->rv;
    else if (!sv_defined(target) || (target->f & F_ROK)) {
        io = io_new();
        sv_set_rv(target, (Obj *)io);
        DEC(io);
    } else {
        const char *name = sv_str(target, NULL);
        Frame *f = cur_frame();
        io = gv_io(gv_fetch(f ? f->pkg : "main", name, strlen(name), true));
    }
    // close whatever was open
    if (io->f && !io->is_std) {
        if (io->is_pipe) {
            fclose(io->f);
            int st;
            waitpid(io->pid, &st, 0);
        } else
            fclose(io->f);
    }
    io->f = NULL;
    free(io->mem);
    io->mem = NULL;
    DEC(io->memsv);
    io->memsv = NULL;
    io->is_std = io->is_pipe = io->eof_seen = false;
    io->lines = 0;
    io->in = io->out = false;
    char mode[8] = "<";
    char *path = NULL;
    SV *mem = NULL;
    char **cmdv = NULL;
    if (n == 1) {
        // two arguments: the mode is part of the name
        size_t l;
        const char *s = sv_str(args[0], &l);
        while (l && isspace((unsigned char)*s)) s++, l--;
        while (l && isspace((unsigned char)s[l - 1])) l--;
        if (l && s[l - 1] == '|') {
            strcpy(mode, "-|");
            l--;
            while (l && isspace((unsigned char)s[l - 1])) l--;
        } else if (l >= 2 && !strncmp(s, "+<", 2)) strcpy(mode, "+<"), s += 2, l -= 2;
        else if (l >= 2 && !strncmp(s, "+>", 2)) strcpy(mode, "+>"), s += 2, l -= 2;
        else if (l >= 2 && !strncmp(s, ">>", 2)) strcpy(mode, ">>"), s += 2, l -= 2;
        else if (l && s[0] == '>') strcpy(mode, ">"), s++, l--;
        else if (l && s[0] == '<') s++, l--;
        else if (l && s[0] == '|') strcpy(mode, "|-"), s++, l--;
        while (l && isspace((unsigned char)*s)) s++, l--;
        path = xstrndup(s, l);
        if (!strcmp(path, "-")) {
            free(path);
            path = NULL;
            io->f = mode[0] == '>' ? stdout : stdin;
            io->is_std = true;
            io->in = mode[0] != '>';
            io->out = mode[0] == '>';
            return true;
        }
    } else if (n >= 2) {
        size_t l;
        const char *m = sv_str(args[0], &l);
        size_t k = 0;
        while (k < l && k < 3 && strchr("+<>-|", m[k])) {
            mode[k] = m[k];
            k++;
        }
        mode[k] = 0;
        if (!k) strcpy(mode, "<");
        if ((args[1]->f & F_ROK) && args[1]->rv->kind == K_SV)
            mem = (SV *)args[1]->rv;
        else if (!strcmp(mode, "-|") || !strcmp(mode, "|-")) {
            if (n > 2) {
                cmdv = xcalloc(n, sizeof(char *));
                for (int i = 1; i < n; i++) cmdv[i - 1] = sv_strdup(args[i]);
            } else
                path = sv_strdup(args[1]);
        } else
            path = sv_strdup(args[1]);
    } else
        die_fmt("Not enough arguments for open");
    bool ok = false;
    if (mem) {
        if (mode[0] == '<') {
            size_t l;
            const char *s = sv_str(mem, &l);
            io->mem = xstrndup(s, l);
            io->memlen = l;
            io->mempos = 0;
            io->in = true;
        } else {
            if (!strcmp(mode, ">") || !sv_defined(mem)) sv_set_pvn(mem, "", 0);
            io->memsv = (SV *)inc((Obj *)mem);
            io->out = true;
        }
        ok = true;
    } else if (!strcmp(mode, "-|") || !strcmp(mode, "|-")) {
        bool reading = mode[0] == '-';
        io->f = spawn_pipe(path, cmdv, reading, &io->pid);
        io->is_pipe = true;
        io->in = reading;
        io->out = !reading;
        ok = io->f != NULL;
    } else {
        const char *fm = !strcmp(mode, "<") ? "r" : !strcmp(mode, ">") ? "w" : !strcmp(mode, ">>") ? "a"
                       : !strcmp(mode, "+<") ? "r+" : !strcmp(mode, "+>") ? "w+" : "r";
        io->f = fopen(path, fm);
        io->in = mode[0] == '<' || mode[0] == '+';
        io->out = mode[0] == '>' || mode[0] == '+';
        ok = io->f != NULL;
        if (!ok) set_errno_sv(errno);
    }
    free(io->name);
    io->name = path ? xstrdup(path) : xstrdup(cmdv ? cmdv[0] : "(string)");
    free(path);
    if (cmdv) {
        for (int i = 0; cmdv[i]; i++) free(cmdv[i]);
        free(cmdv);
    }
    return ok;
}

static bool do_close(IO *io) {
    if (!io) return false;
    bool ok = true;
    if (io->memsv) {
        DEC(io->memsv);
        io->memsv = NULL;
        return true;
    }
    if (io->mem) {
        free(io->mem);
        io->mem = NULL;
        return true;
    }
    if (!io->f) return false;
    if (io->is_std) {
        fflush(io->f);
        if (io->f != stdin && io->f != stdout && io->f != stderr) fclose(io->f);
        io->f = NULL;
        return true;
    }
    if (io->is_pipe) {
        fclose(io->f);
        int st = 0;
        waitpid(io->pid, &st, 0);
        set_child_status(st);
        ok = st == 0;
    } else
        ok = fclose(io->f) == 0;
    io->f = NULL;
    io->lines = 0;
    return ok;
}

// --- file tests --------------------------------------------------------------

static struct stat last_stat;
static bool last_stat_ok;

static void op_filetest(int arg) {
    int op = arg & 0xff;
    bool is_fh = arg >> 8;
    SV *a = as_sv(pop());
    struct stat st;
    bool ok;
    if (is_fh && !strcmp(sv_str(a, NULL), "_")) {
        st = last_stat;
        ok = last_stat_ok;
    } else {
        IO *io = (a->f & F_ROK) || is_fh ? io_of(a, false) : NULL;
        if (io && io->f) ok = fstat(fileno(io->f), &st) == 0;
        else {
            const char *path = sv_str(a, NULL);
            ok = (op == 'l' ? stat(path, &st) : stat(path, &st)) == 0;
        }
        last_stat = st;
        last_stat_ok = ok;
    }
    DEC(a);
    if (!ok) {
        PUSH(op == 'e' || op == 'f' || op == 'd' ? (SV *)inc((Obj *)sv_no) : sv_new());
        return;
    }
    SV *r;
    switch (op) {
    case 'e': r = bool_sv(true); break;
    case 'f': r = bool_sv(S_ISREG(st.st_mode)); break;
    case 'd': r = bool_sv(S_ISDIR(st.st_mode)); break;
    case 'l': r = bool_sv(S_ISLNK(st.st_mode)); break;
    case 'p': r = bool_sv(S_ISFIFO(st.st_mode)); break;
    #ifdef S_ISSOCK
    case 'S': r = bool_sv(S_ISSOCK(st.st_mode)); break;
#endif
    case 'b': r = bool_sv(S_ISBLK(st.st_mode)); break;
    case 'c': r = bool_sv(S_ISCHR(st.st_mode)); break;
    case 's': r = st.st_size > 0 ? sv_iv(st.st_size) : (SV *)inc((Obj *)sv_no); break;
    case 'z': r = bool_sv(st.st_size == 0); break;
    case 'r': case 'R': r = bool_sv(st.st_mode & 0444); break;
    case 'w': case 'W': r = bool_sv(st.st_mode & 0222); break;
    case 'x': case 'X': r = bool_sv(st.st_mode & 0111); break;
    case 'o': case 'O': r = bool_sv(true); break;
    case 'u': r = bool_sv(st.st_mode & 04000); break;
    case 'g': r = bool_sv(st.st_mode & 02000); break;
    case 'k': r = bool_sv(st.st_mode & 01000); break;
    case 'M': case 'A': case 'C': {
        time_t t = op == 'M' ? st.st_mtime : op == 'A' ? st.st_atime : st.st_ctime;
        SV *bt = gv_fetchs("main::^T")->sv;
        double start = bt ? sv_nvval(bt) : (double)time(NULL);
        r = sv_nv((start - (double)t) / 86400.0);
        break;
    }
    case 't': r = bool_sv(isatty(0)); break;
    default: r = sv_new();
    }
    PUSH(r);
}

// --- running programs --------------------------------------------------------

static void op_backtick(int ctx) {
    SV *cmd = as_sv(pop());
    pid_t pid;
    FILE *p = spawn_pipe(sv_str(cmd, NULL), NULL, true, &pid);
    DEC(cmd);
    if (!p) {
        if (ctx == CTX_SCALAR) PUSH(sv_new());
        return;
    }
    Buf b = {0};
    char tmp[4096];
    size_t r;
    while ((r = fread(tmp, 1, sizeof tmp, p)) > 0) buf_add(&b, tmp, r);
    fclose(p);
    int st = 0;
    waitpid(pid, &st, 0);
    set_child_status(st);
    if (ctx == CTX_LIST) {
        size_t s = 0;
        for (size_t i = 0; i < b.len; i++)
            if (b.p[i] == '\n') {
                PUSH(sv_pvn(b.p + s, i + 1 - s));
                s = i + 1;
            }
        if (s < b.len) PUSH(sv_pvn(b.p + s, b.len - s));
    } else
        PUSH(sv_pvn(b.p ? b.p : "", b.len));
    free(b.p);
}

static int do_system(SV **args, int n, bool exec_only) {
    fflush(stdout);
    fflush(stderr);
    env_sync();
    char **argv = NULL;
    char *cmd = NULL;
    if (n == 1) cmd = sv_strdup(args[0]);
    else {
        argv = xcalloc(n + 1, sizeof(char *));
        for (int i = 0; i < n; i++) argv[i] = sv_strdup(args[i]);
    }
    if (exec_only) {
        if (argv) execvp(argv[0], argv);
        else execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        set_errno_sv(errno);
        return -1;
    }
    pid_t p = fork();
    if (p == 0) {
        if (argv) execvp(argv[0], argv);
        else execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int st = -1;
    if (p > 0) waitpid(p, &st, 0);
    if (argv) {
        for (int i = 0; i < n; i++) free(argv[i]);
        free(argv);
    }
    free(cmd);
    set_child_status(st);
    return st;
}

// --- glob() ------------------------------------------------------------------

static bool glob_match(const char *p, const char *s) {
    for (; *p; p++, s++) {
        if (*p == '*') {
            while (p[1] == '*') p++;
            if (!p[1]) return true;
            for (; *s; s++)
                if (glob_match(p + 1, s)) return true;
            return glob_match(p + 1, s);
        }
        if (!*s) return false;
        if (*p == '?') continue;
        if (*p == '[') {
            const char *e = strchr(p + 1, ']');
            if (!e) return *s == '[';
            bool neg = p[1] == '!' || p[1] == '^';
            bool in = false;
            for (const char *q = p + 1 + neg; q < e; q++) {
                if (q + 2 < e && q[1] == '-') {
                    if (*s >= q[0] && *s <= q[2]) in = true;
                    q += 2;
                } else if (*q == *s)
                    in = true;
            }
            if (in == neg) return false;
            p = e;
            continue;
        }
        if (*p == '\\' && p[1]) p++;
        if (*p != *s) return false;
    }
    return !*s;
}

static int cmp_strp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void glob_expand(const char *pat, AV *out) {
    // braces first: a{b,c}d -> abd acd
    const char *ob = strchr(pat, '{');
    if (ob) {
        const char *cb = strchr(ob, '}');
        if (cb) {
            const char *s = ob + 1;
            for (;;) {
                const char *c = s;
                while (c < cb && *c != ',') c++;
                Buf b = {0};
                buf_add(&b, pat, ob - pat);
                buf_add(&b, s, c - s);
                buf_adds(&b, cb + 1);
                glob_expand(buf_cstr(&b), out);
                free(b.p);
                if (c >= cb) break;
                s = c + 1;
            }
            return;
        }
    }
    if (!strpbrk(pat, "*?[")) {
        av_push(out, sv_pv(pat));
        return;
    }
    // the directory part may not have wildcards (good enough)
    const char *slash = strrchr(pat, '/');
    char dir[1024];
    const char *base = pat;
    if (slash) {
        snprintf(dir, sizeof dir, "%.*s", (int)(slash - pat), pat);
        if (!dir[0]) strcpy(dir, "/");
        base = slash + 1;
    } else
        strcpy(dir, ".");
    DIR *d = opendir(dir);
    if (!d) return;
    char **names = NULL;
    size_t nn = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' && base[0] != '.') continue;
        if (glob_match(base, e->d_name)) {
            names = xrealloc(names, (nn + 1) * sizeof(char *));
            if (slash) {
                char full[2048];
                snprintf(full, sizeof full, "%.*s/%s", (int)(slash - pat), pat, e->d_name);
                names[nn++] = xstrdup(full);
            } else
                names[nn++] = xstrdup(e->d_name);
        }
    }
    closedir(d);
    qsort(names, nn, sizeof(char *), cmp_strp);
    for (size_t i = 0; i < nn; i++) {
        av_push(out, sv_pv(names[i]));
        free(names[i]);
    }
    free(names);
}

// --- dereferencing helpers ---------------------------------------------------

static AV *deref_av(SV *r, bool lv, const char *pkg) {
    if (r->f & F_ROK) {
        if (r->rv->kind == K_AV) return (AV *)inc(r->rv);
        CV *m = overload_method(r, "@{}");
        if (m) {
            SV *x = call_overload(m, r, NULL, false);
            AV *a = (x->f & F_ROK) && x->rv->kind == K_AV ? (AV *)inc(x->rv) : av_new();
            DEC(x);
            return a;
        }
        die_fmt("Not an ARRAY reference");
    }
    if (!sv_defined(r)) {
        if (lv) {
            AV *a = av_new();
            sv_set_rv(r, (Obj *)a);
            return a; // the reference holds one count, the stack the other
        }
        return av_new();
    }
    const char *name = sv_str(r, NULL);
    return (AV *)inc((Obj *)gv_av(gv_fetch(pkg, name, strlen(name), true)));
}

static HV *deref_hv(SV *r, bool lv, const char *pkg) {
    if (r->f & F_ROK) {
        if (r->rv->kind == K_HV) return (HV *)inc(r->rv);
        CV *m = overload_method(r, "%{}");
        if (m) {
            SV *x = call_overload(m, r, NULL, false);
            HV *h = (x->f & F_ROK) && x->rv->kind == K_HV ? (HV *)inc(x->rv) : hv_new();
            DEC(x);
            return h;
        }
        die_fmt("Not a HASH reference");
    }
    if (!sv_defined(r)) {
        if (lv) {
            HV *h = hv_new();
            sv_set_rv(r, (Obj *)h);
            return h;
        }
        return hv_new();
    }
    const char *name = sv_str(r, NULL);
    return (HV *)inc((Obj *)gv_hv(gv_fetch(pkg, name, strlen(name), true)));
}

// *name = VALUE
static void glob_assign(SV *val, const char *name, const char *pkg) {
    if (name[0] == '*') name++;
    GV *g = gv_fetch(pkg, name, strlen(name), true);
    if (val->f & F_ROK) {
        Obj *o = val->rv;
        switch (o->kind) {
        case K_CV: {
            CV *old = g->cv;
            g->cv = (CV *)inc(o);
            DEC(old);
            g->declared = true;
            break;
        }
        case K_AV: {
            AV *old = g->av;
            g->av = (AV *)inc(o);
            DEC(old);
            break;
        }
        case K_HV: {
            HV *old = g->hv;
            g->hv = (HV *)inc(o);
            DEC(old);
            break;
        }
        case K_IO: {
            IO *old = g->io;
            g->io = (IO *)inc(o);
            DEC(old);
            break;
        }
        default: {
            SV *old = g->sv;
            g->sv = (SV *)inc(o);
            DEC(old);
        }
        }
        return;
    }
    // *a = *b (or a name): alias every slot
    const char *other = sv_str(val, NULL);
    if (other[0] == '*') other++;
    GV *o = gv_fetch(pkg, other, strlen(other), true);
    if (o == g) return;
#define ALIAS(field)                       \
    if (o->field) {                        \
        INC(o->field);                     \
        DEC(g->field);                     \
        g->field = o->field;               \
    }
    gv_sv(o);
    gv_av(o);
    gv_hv(o);
    ALIAS(sv);
    ALIAS(av);
    ALIAS(hv);
    ALIAS(cv);
    ALIAS(io);
#undef ALIAS
}
