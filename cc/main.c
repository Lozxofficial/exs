// cc and c++: the driver, and the small utilities the compiler shares.
//
//   cc [-c | -S | -E] [-o out] [-I dir] [-D name[=val]] [-U name] [-L dir] [-l lib]
//      [-x c|c++|assembler] [-w] [--sysroot dir] files...
//
// .c (and .cc/.cpp/.cxx in C++) files are compiled to assembly, .s files
// are assembled by the shared assembler (user/as), and the objects are
// linked with crt0.o and libc.a into a static exs program by link.c.
// Options that only tune other compilers (-O2, -g, -Wall, -std=...) are
// accepted and ignored.
#include "cc.h"
#include "../user/as/as.h"
#include <sys/stat.h>
#include <unistd.h>

#ifndef CC_PREFIX
#define CC_PREFIX "/usr"
#endif

StringArray include_paths;
StringArray system_include_paths;
bool opt_fcommon = false;
bool cplusplus;
char *base_file;
bool opt_w;

// --- utilities ---

void strarray_push(StringArray *arr, char *s) {
    if (!arr->data) {
        arr->data = calloc(8, sizeof(char *));
        arr->capacity = 8;
    }
    if (arr->capacity == arr->len) {
        arr->data = realloc(arr->data, sizeof(char *) * arr->capacity * 2);
        arr->capacity *= 2;
    }
    arr->data[arr->len++] = s;
}

char *format(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *buf = NULL;
    if (vasprintf(&buf, fmt, ap) < 0) error("out of memory");
    va_end(ap);
    return buf;
}

void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) error("out of memory");
    return p;
}

char *xstrndup(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) error("out of memory");
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

void str_add(Str *s, const char *p, size_t n) {
    if (s->len + n + 1 > s->cap) {
        size_t cap = s->cap ? s->cap : 256;
        while (cap < s->len + n + 1) cap *= 2;
        s->buf = realloc(s->buf, cap);
        if (!s->buf) error("out of memory");
        s->cap = cap;
    }
    memcpy(s->buf + s->len, p, n);
    s->len += n;
    s->buf[s->len] = 0;
}

void str_puts(Str *s, const char *p) { str_add(s, p, strlen(p)); }

void str_printf(Str *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *buf = NULL;
    int n = vasprintf(&buf, fmt, ap);
    va_end(ap);
    if (n < 0) error("out of memory");
    str_add(s, buf, n);
    free(buf);
}

void error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "cc: error: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

// Hash map with open addressing (FNV-1a).
#define INIT_SIZE 16
#define HIGH_WATERMARK 70
#define LOW_WATERMARK 50
#define TOMBSTONE ((void *)-1)

static uint64_t fnv_hash(const char *s, int len) {
    uint64_t hash = 0xcbf29ce484222325;
    for (int i = 0; i < len; i++) {
        hash *= 0x100000001b3;
        hash ^= (unsigned char)s[i];
    }
    return hash;
}

static void rehash(HashMap *map) {
    int nkeys = 0;
    for (int i = 0; i < map->capacity; i++)
        if (map->buckets[i].key && map->buckets[i].key != TOMBSTONE) nkeys++;
    int cap = map->capacity;
    while ((nkeys * 100) / cap >= LOW_WATERMARK) cap *= 2;
    HashMap map2 = {0};
    map2.buckets = xcalloc(cap, sizeof(HashEntry));
    map2.capacity = cap;
    for (int i = 0; i < map->capacity; i++) {
        HashEntry *ent = &map->buckets[i];
        if (ent->key && ent->key != TOMBSTONE) hashmap_put2(&map2, ent->key, ent->keylen, ent->val);
    }
    free(map->buckets);
    *map = map2;
}

static bool match(HashEntry *ent, const char *key, int keylen) {
    return ent->key && ent->key != TOMBSTONE && ent->keylen == keylen && memcmp(ent->key, key, keylen) == 0;
}

static HashEntry *get_entry(HashMap *map, const char *key, int keylen) {
    if (!map->buckets) return NULL;
    uint64_t hash = fnv_hash(key, keylen);
    for (int i = 0; i < map->capacity; i++) {
        HashEntry *ent = &map->buckets[(hash + i) % map->capacity];
        if (match(ent, key, keylen)) return ent;
        if (ent->key == NULL) return NULL;
    }
    return NULL;
}

static HashEntry *get_or_insert_entry(HashMap *map, const char *key, int keylen) {
    if (!map->buckets) {
        map->buckets = xcalloc(INIT_SIZE, sizeof(HashEntry));
        map->capacity = INIT_SIZE;
    } else if ((map->used * 100) / map->capacity >= HIGH_WATERMARK) {
        rehash(map);
    }
    uint64_t hash = fnv_hash(key, keylen);
    for (int i = 0; i < map->capacity; i++) {
        HashEntry *ent = &map->buckets[(hash + i) % map->capacity];
        if (match(ent, key, keylen)) return ent;
        if (ent->key == TOMBSTONE) {
            ent->key = (char *)key;
            ent->keylen = keylen;
            return ent;
        }
        if (ent->key == NULL) {
            ent->key = (char *)key;
            ent->keylen = keylen;
            map->used++;
            return ent;
        }
    }
    unreachable();
}

void *hashmap_get(HashMap *map, const char *key) { return hashmap_get2(map, key, (int)strlen(key)); }

void *hashmap_get2(HashMap *map, const char *key, int keylen) {
    HashEntry *ent = get_entry(map, key, keylen);
    return ent ? ent->val : NULL;
}

void hashmap_put(HashMap *map, const char *key, void *val) { hashmap_put2(map, key, (int)strlen(key), val); }

void hashmap_put2(HashMap *map, const char *key, int keylen, void *val) {
    HashEntry *ent = get_or_insert_entry(map, key, keylen);
    ent->val = val;
}

void hashmap_delete(HashMap *map, const char *key) { hashmap_delete2(map, key, (int)strlen(key)); }

void hashmap_delete2(HashMap *map, const char *key, int keylen) {
    HashEntry *ent = get_entry(map, key, keylen);
    if (ent) ent->key = TOMBSTONE;
}

// --- the driver ---

static StringArray opt_D, opt_U, opt_L, inputs;
static char *opt_o;
static bool opt_c, opt_S, opt_E, opt_v, opt_nostdlib, opt_nostdinc;
static char *opt_x;
static char *sysroot;

static void usage(int status) {
    fprintf(status ? stderr : stdout,
            "usage: %s [-c|-S|-E] [-o out] [-Idir] [-Dname[=val]] [-Uname] [-Ldir] [-llib] [-x lang] files...\n",
            cplusplus ? "c++" : "cc");
    exit(status);
}

static bool endswith(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

static char *replace_ext(const char *path, const char *ext) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    char *s = strdup(base);
    char *dot = strrchr(s, '.');
    if (dot) *dot = 0;
    return format("%s%s", s, ext);
}

static bool is_cxx_source(const char *p) {
    return endswith(p, ".cc") || endswith(p, ".cpp") || endswith(p, ".cxx") || endswith(p, ".C") || endswith(p, ".c++");
}

static char *opt_arg(int argc, char **argv, int *i, const char *opt) {
    size_t n = strlen(opt);
    if (argv[*i][n]) return argv[*i] + n;
    if (*i + 1 >= argc) error("missing argument to %s", opt);
    return argv[++*i];
}

static void parse_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (!strcmp(a, "--help")) usage(0);
        if (!strcmp(a, "-o")) {
            if (++i >= argc) usage(1);
            opt_o = argv[i];
        } else if (!strncmp(a, "-o", 2)) opt_o = a + 2;
        else if (!strcmp(a, "-c")) opt_c = true;
        else if (!strcmp(a, "-S")) opt_S = true;
        else if (!strcmp(a, "-E")) opt_E = true;
        else if (!strcmp(a, "-v") || !strcmp(a, "--version")) opt_v = true;
        else if (!strcmp(a, "-w")) opt_w = true;
        else if (!strcmp(a, "-fcommon")) opt_fcommon = true;
        else if (!strcmp(a, "-fno-common")) opt_fcommon = false;
        else if (!strcmp(a, "-nostdlib")) opt_nostdlib = true;
        else if (!strcmp(a, "-nostdinc")) opt_nostdinc = true;
        else if (!strncmp(a, "-I", 2)) strarray_push(&include_paths, opt_arg(argc, argv, &i, "-I"));
        else if (!strcmp(a, "-isystem")) {
            if (++i >= argc) usage(1);
            strarray_push(&system_include_paths, argv[i]);
        } else if (!strncmp(a, "-D", 2)) strarray_push(&opt_D, opt_arg(argc, argv, &i, "-D"));
        else if (!strncmp(a, "-U", 2)) strarray_push(&opt_U, opt_arg(argc, argv, &i, "-U"));
        else if (!strncmp(a, "-L", 2)) strarray_push(&opt_L, opt_arg(argc, argv, &i, "-L"));
        else if (!strncmp(a, "-l", 2)) strarray_push(&inputs, format("-l%s", opt_arg(argc, argv, &i, "-l")));
        else if (!strncmp(a, "-x", 2)) opt_x = opt_arg(argc, argv, &i, "-x");
        else if (!strncmp(a, "--sysroot=", 10)) sysroot = a + 10;
        else if (!strcmp(a, "--sysroot")) {
            if (++i >= argc) usage(1);
            sysroot = argv[i];
        } else if (!strcmp(a, "-")) strarray_push(&inputs, a);
        else if (a[0] == '-' && a[1]) {
            // -O2, -g, -Wall, -std=..., -pedantic, -static, -fno-pic, -march=...: nothing to do
        } else {
            if (opt_x && !strcmp(opt_x, "c++")) strarray_push(&inputs, format("\x01%s", a));
            else if (opt_x && !strcmp(opt_x, "c")) strarray_push(&inputs, format("\x02%s", a));
            else if (opt_x && (!strcmp(opt_x, "assembler") || !strcmp(opt_x, "asm"))) strarray_push(&inputs, format("\x03%s", a));
            else strarray_push(&inputs, a);
        }
    }
}

static char *prefix(void) {
    if (sysroot) return sysroot;
    char *e = getenv("EXS_CC_PREFIX");
    return e ? e : CC_PREFIX;
}

static void write_file(char *path, const void *data, size_t len) {
    FILE *f = (!path || !strcmp(path, "-")) ? stdout : fopen(path, "wb");
    if (!f) error("cannot open %s: %s", path, strerror(errno));
    if (len && fwrite(data, 1, len, f) != len) error("cannot write %s", path);
    if (f != stdout) fclose(f);
}

static void print_tokens(Token *tok, FILE *out) {
    int line = 1;
    for (; tok->kind != TK_EOF; tok = tok->next) {
        if (line > 1 && tok->at_bol) fprintf(out, "\n");
        if (tok->has_space && !tok->at_bol) fprintf(out, " ");
        fprintf(out, "%.*s", tok->len, tok->loc);
        line++;
    }
    fprintf(out, "\n");
}

static void add_system_dir(char *d) {
    strarray_push(&system_include_paths, d);
    strarray_push(&include_paths, d);
}

static void setup_includes(void) {
    // -isystem directories, then cc's own, then libc's
    StringArray isys = system_include_paths;
    system_include_paths = (StringArray){0};
    for (int i = 0; i < isys.len; i++) add_system_dir(isys.data[i]);
    if (opt_nostdinc) return;
    char *p = prefix();
    // cc's own headers (stddef.h, stdarg.h, ...) come before libc's
    add_system_dir(format("%s/lib/cc/include/c++", p)); // only C++ names (no .h) live there
    add_system_dir(format("%s/lib/cc/include", p));
    add_system_dir(format("%s/include", p));
    add_system_dir(format("%s/lib/cc/include-fixed", p)); // reached by libc's #include_next
}

// Compile one C or C++ file to assembly text.
static char *compile(char *path, bool cxx) {
    cplusplus = cxx;
    base_file = path;
    init_macros();
    for (int i = 0; i < opt_D.len; i++) {
        char *d = opt_D.data[i];
        char *eq = strchr(d, '=');
        if (eq) define_macro(xstrndup(d, eq - d), eq + 1);
        else define_macro(d, "1");
    }
    for (int i = 0; i < opt_U.len; i++) undef_macro(opt_U.data[i]);

    Token *tok = tokenize_file(path, false);
    if (!tok) error("%s: %s", path, strerror(errno));
    tok = preprocess(tok);
    if (opt_E) {
        FILE *out = opt_o ? fopen(opt_o, "w") : stdout;
        if (!out) error("cannot open %s", opt_o);
        print_tokens(tok, out);
        if (out != stdout) fclose(out);
        return NULL;
    }
    Obj *prog = parse(tok);
    Str s = {0};
    codegen(prog, &s);
    return s.buf ? s.buf : strdup("");
}

static unsigned char *assemble(char *text, char *name, size_t *len) {
    unsigned char *elf;
    char err[4096];
    if (as_assemble(text, name, &elf, len, err, sizeof(err))) {
        fprintf(stderr, "%s", err);
        if (getenv("CC_KEEP_ASM")) write_file("cc-failed.s", text, strlen(text));
        exit(1);
    }
    return elf;
}

static Object *load_object(const char *path, const uint8_t *d, size_t n) {
    char *err = NULL;
    Object *o = obj_read_elf(path, d, n, &err);
    if (!o) error("%s: %s", path, err ? err : "not an object file");
    return o;
}

static void add_file_object(Linker *ld, const char *path) {
    size_t n;
    uint8_t *d = read_whole_file(path, &n);
    if (!d) error("cannot read %s: %s", path, strerror(errno));
    link_add_object(ld, load_object(path, d, n));
}

static void add_archive(Linker *ld, const char *path) {
    size_t n;
    uint8_t *d = read_whole_file(path, &n);
    if (!d) error("cannot read %s: %s", path, strerror(errno));
    char *err = NULL;
    Archive *a = archive_read(path, d, n, &err);
    if (!a) error("%s: %s", path, err ? err : "not an archive");
    link_add_archive(ld, a);
}

static char *find_lib(char *name) {
    for (int i = 0; i < opt_L.len; i++) {
        char *p = format("%s/lib%s.a", opt_L.data[i], name);
        struct stat st;
        if (!stat(p, &st)) return p;
    }
    char *p = format("%s/lib/lib%s.a", prefix(), name);
    struct stat st;
    if (!stat(p, &st)) return p;
    return NULL;
}

int main(int argc, char **argv) {
    char *prog = strrchr(argv[0], '/');
    prog = prog ? prog + 1 : argv[0];
    cplusplus = strstr(prog, "++") || !strcmp(prog, "cxx");
    bool default_cxx = cplusplus;
    parse_args(argc, argv);
    if (opt_v) {
        printf("exs cc 1.0 (C11 and C++17 subset, x86-64)\n");
        if (inputs.len == 0) return 0;
    }
    if (inputs.len == 0) usage(1);
    setup_includes();

    int nsrc = 0;
    for (int i = 0; i < inputs.len; i++)
        if (inputs.data[i][0] != '-' || !strcmp(inputs.data[i], "-")) nsrc++;
    if (opt_o && (opt_c || opt_S || opt_E) && nsrc > 1) error("cannot specify -o with -c, -S or -E with multiple files");

    Linker *ld = NULL;
    bool link = !opt_c && !opt_S && !opt_E;
    if (link) {
        ld = xcalloc(1, sizeof(Linker));
        ld->base = 0x400000;
        ld->entry = "_start";
        if (!opt_nostdlib) {
            add_file_object(ld, format("%s/lib/crt0.o", prefix()));
        }
    }

    for (int i = 0; i < inputs.len; i++) {
        char *in = inputs.data[i];
        int lang = 0; // 0 by extension, 1 c++, 2 c, 3 asm
        if (in[0] >= 1 && in[0] <= 3) lang = *in++;
        if (!strncmp(in, "-l", 2)) {
            if (!link) continue;
            char *lib = find_lib(in + 2);
            // the math, thread and dl functions are all in libc
            if (!lib && (!strcmp(in + 2, "m") || !strcmp(in + 2, "c") || !strcmp(in + 2, "pthread") ||
                         !strcmp(in + 2, "dl") || !strcmp(in + 2, "rt")))
                continue;
            if (!lib) error("cannot find -l%s", in + 2);
            add_archive(ld, lib);
            continue;
        }
        if (lang == 0) {
            if (endswith(in, ".o")) {
                if (!link) continue;
                add_file_object(ld, in);
                continue;
            }
            if (endswith(in, ".a")) {
                if (link) add_archive(ld, in);
                continue;
            }
            if (endswith(in, ".s") || endswith(in, ".S")) lang = 3;
            else if (is_cxx_source(in)) lang = 1;
            else if (endswith(in, ".c") || !strcmp(in, "-")) lang = default_cxx ? 1 : 2;
            else error("%s: unknown file type", in);
        }

        char *text;
        if (lang == 3) {
            text = read_file(in);
            if (!text) error("cannot read %s: %s", in, strerror(errno));
            if (opt_S || opt_E) continue;
        } else {
            text = compile(in, lang == 1);
            if (opt_E) continue;
            if (opt_S) {
                char *out = opt_o ? opt_o : replace_ext(in, ".s");
                write_file(out, text, strlen(text));
                continue;
            }
        }
        size_t len;
        unsigned char *elf = assemble(text, in, &len);
        if (opt_c) {
            write_file(opt_o ? opt_o : replace_ext(in, ".o"), elf, len);
            continue;
        }
        link_add_object(ld, load_object(in, elf, len));
    }

    if (!link) return 0;
    if (!opt_nostdlib) {
        if (default_cxx || cplusplus) {
            char *lib = find_lib("c++");
            if (lib) add_archive(ld, lib);
        }
        add_archive(ld, format("%s/lib/libc.a", prefix()));
    }
    char *out = opt_o ? opt_o : "a.out";
    if (!link_write(ld, out)) {
        fprintf(stderr, "ld: %s\n", ld->error);
        return 1;
    }
    chmod(out, 0755);
    return 0;
}
