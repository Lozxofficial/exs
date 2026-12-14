// The PE loader: maps an .exe or .dll, relocates it, resolves its imports
// against the built-in DLLs or other .dll files, sets up its TLS, and runs
// its entry point. Also the TEB/PEB and exwin's main().
#include "win.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

_Static_assert(offsetof(struct teb, self) == 0x30, "TEB self");
_Static_assert(offsetof(struct teb, tls_pointer) == 0x58, "TEB TLS pointer");
_Static_assert(offsetof(struct teb, peb) == 0x60, "TEB PEB");
_Static_assert(offsetof(struct teb, last_error) == 0x68, "TEB last error");
_Static_assert(offsetof(struct teb, tls_slots) == 0x1480, "TEB TLS slots");
_Static_assert(offsetof(struct peb, image_base) == 0x10, "PEB image base");
_Static_assert(offsetof(struct peb, process_heap) == 0x30, "PEB heap");

struct module *modules, *main_module;
int verbose;
int win_argc;
char **win_argv;
const char *exe_path;
struct peb the_peb;

static void die(const char *fmt, const char *a, const char *b) {
    fprintf(stderr, "exwin: ");
    fprintf(stderr, fmt, a, b);
    fputc('\n', stderr);
    exit(126);
}

static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (uint32_t)rd16(p + 2) << 16; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

// --- the GS base: Windows code finds its TEB at gs:[0x30] ---

#define ARCH_SET_GS 0x1001

static long sys_arch_prctl(long code, unsigned long addr) {
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(158), "D"(code), "S"(addr) : "rcx", "r11", "memory");
    return r;
}

static __thread struct teb *cur_teb;

struct teb *teb_current(void) { return cur_teb; }

void teb_set(struct teb *t) {
    cur_teb = t;
    if (sys_arch_prctl(ARCH_SET_GS, (unsigned long)t) < 0)
        die("this kernel cannot set the GS base (exwin needs exs 0.3 or later)%s%s", "", "");
}

static uint64_t next_tid = 1000;

struct teb *teb_new(void *stack_base, void *stack_limit) {
    struct teb *t = calloc(1, sizeof(*t));
    if (!t) return 0;
    t->self = t;
    t->stack_base = stack_base;
    t->stack_limit = stack_limit;
    t->pid = getpid();
    t->tid = __atomic_fetch_add(&next_tid, 4, __ATOMIC_RELAXED);
    t->peb = &the_peb;
    t->tls_pointer = t->module_tls;
    return t;
}

// Each module with a TLS directory gets an index; every thread gets its own
// copy of that module's template there.
void tls_init_thread(struct teb *t) {
    for (struct module *m = modules; m; m = m->next) {
        if (m->tls_index < 0) continue;
        uint8_t *block = calloc(1, m->tls_size + m->tls_zero + 16);
        if (!block) die("out of memory for TLS%s%s", "", "");
        memcpy(block, m->tls_template, m->tls_size);
        t->module_tls[m->tls_index] = block;
    }
}

void tls_detach_thread(struct teb *t) {
    for (int i = 0; i < TLS_MODULES; i++) {
        free(t->module_tls[i]);
        t->module_tls[i] = 0;
    }
}

// --- modules ---

static void lower(char *s) {
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s += 32;
}

static const char *base_name(const char *p) {
    const char *b = p;
    for (; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

// "KERNEL32" or "kernel32.DLL" -> "kernel32.dll"
static void norm_name(char *out, size_t max, const char *name) {
    snprintf(out, max, "%s", base_name(name));
    lower(out);
    if (!strchr(out, '.') && strlen(out) + 4 < max) strcat(out, ".dll");
}

struct module *find_module(const char *name) {
    char n[64];
    norm_name(n, sizeof(n), name);
    for (struct module *m = modules; m; m = m->next)
        if (!strcmp(m->name, n)) return m;
    return 0;
}

struct module *module_from_handle(void *h) {
    if (!h) return main_module;
    for (struct module *m = modules; m; m = m->next)
        if ((void *)m->base == h) return m;
    return 0;
}

static struct module *add_module(const char *name) {
    struct module *m = calloc(1, sizeof(*m));
    if (!m) die("out of memory%s%s", "", "");
    norm_name(m->name, sizeof(m->name), name);
    m->tls_index = -1;
    // keep load order: the program first, then what it needs
    struct module **pp = &modules;
    while (*pp) pp = &(*pp)->next;
    *pp = m;
    return m;
}

// The built-in DLLs. The api-ms-win-crt-* "API sets" that programs built
// against the Universal CRT import are all ucrtbase.dll.
static const struct {
    const char *name;
    const struct export *exports;
} builtin_dlls[] = {
    {"kernel32.dll", kernel32_exports},   {"kernelbase.dll", kernel32_exports},
    {"msvcrt.dll", msvcrt_exports},       {"ucrtbase.dll", ucrt_exports},
    {"vcruntime140.dll", ucrt_exports},   {"vcruntime140_1.dll", ucrt_exports},
    {"ntdll.dll", ntdll_exports},         {"user32.dll", user32_exports},
    {"advapi32.dll", advapi32_exports},
};

static const struct export *builtin_table(const char *n) {
    if (!strncmp(n, "api-ms-win-crt-", 15)) return ucrt_exports;
    if (!strncmp(n, "api-ms-win-core-", 16)) return kernel32_exports;
    for (size_t i = 0; i < sizeof(builtin_dlls) / sizeof(builtin_dlls[0]); i++)
        if (!strcmp(n, builtin_dlls[i].name)) return builtin_dlls[i].exports;
    return 0;
}

static void *table_lookup(const struct export *t, const char *name) {
    for (; t->name; t++)
        if (!strcmp(t->name, name)) return t->addr;
    return 0;
}

void *lookup_builtin(const char *dll, const char *name) {
    char n[64];
    norm_name(n, sizeof(n), dll);
    const struct export *t = builtin_table(n);
    if (!t) return 0;
    void *p = table_lookup(t, name);
    // ucrtbase has most of msvcrt's functions under the same names
    if (!p && t == ucrt_exports) p = table_lookup(msvcrt_exports, name);
    if (!p && t == msvcrt_exports) p = table_lookup(ucrt_exports, name);
    return p;
}

// --- calls to functions exwin doesn't have ---

__attribute__((noreturn)) static void unimplemented(const char *what) {
    crt_flush_all();
    fprintf(stderr, "exwin: the program called %s, which exwin does not have yet\n", what);
    exit(127);
}

// A small piece of code per missing import: loads its name and jumps to
// unimplemented(), so the program runs until it actually calls it.
void *unimplemented_stub(const char *dll, const char *name) {
    static uint8_t *code;
    static size_t used, cap;
    if (!code || used + 32 > cap) {
        cap = 65536;
        code = mmap(0, cap, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (code == MAP_FAILED) die("out of memory%s%s", "", "");
        used = 0;
    }
    size_t n = strlen(dll) + strlen(name) + 2;
    char *what = malloc(n);
    if (!what) die("out of memory%s%s", "", "");
    snprintf(what, n, "%s!%s", dll, name);
    uint8_t *p = code + used;
    uint64_t a = (uint64_t)what, f = (uint64_t)unimplemented;
    p[0] = 0x48, p[1] = 0xBF; // mov rdi, imm64
    memcpy(p + 2, &a, 8);
    p[10] = 0x48, p[11] = 0xB8; // mov rax, imm64
    memcpy(p + 12, &f, 8);
    p[20] = 0x48, p[21] = 0x83, p[22] = 0xE4, p[23] = 0xF0; // and rsp, -16
    p[24] = 0xFF, p[25] = 0xD0;                               // call rax
    used += 32;
    return p;
}

// --- loading a PE file ---

struct pe {
    uint8_t *file;
    size_t file_size;
    const uint8_t *opt;
    uint32_t n_dirs;
    uint32_t dir_rva[16], dir_size[16];
};

static uint8_t *read_file(const char *path, size_t *size) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) {
        close(fd);
        return 0;
    }
    uint8_t *buf = malloc(st.st_size);
    size_t got = 0;
    while (buf && got < (size_t)st.st_size) {
        ssize_t r = read(fd, buf + got, st.st_size - got);
        if (r <= 0) break;
        got += r;
    }
    close(fd);
    if (!buf || got != (size_t)st.st_size) {
        free(buf);
        return 0;
    }
    *size = got;
    return buf;
}

// Checks the headers; returns an error message or 0.
static const char *parse_pe(struct pe *pe) {
    const uint8_t *f = pe->file;
    if (pe->file_size < 0x40 || f[0] != 'M' || f[1] != 'Z') return "not a Windows program (no MZ header)";
    uint32_t off = rd32(f + 0x3C);
    if (off + 24 > pe->file_size || memcmp(f + off, "PE\0\0", 4)) return "an MS-DOS program, not a Windows one";
    uint16_t machine = rd16(f + off + 4);
    if (machine == 0x14C) return "a 32-bit Windows program; exwin runs 64-bit (x64) programs only";
    if (machine == 0xAA64) return "an ARM64 Windows program; exwin runs x64 programs only";
    if (machine != 0x8664) return "not an x64 Windows program";
    uint16_t opt_size = rd16(f + off + 20);
    pe->opt = f + off + 24;
    if (off + 24 + opt_size > pe->file_size || opt_size < 112 || rd16(pe->opt) != 0x20B)
        return "damaged PE header";
    pe->n_dirs = rd32(pe->opt + 108);
    if (pe->n_dirs > 16) pe->n_dirs = 16;
    if (112 + pe->n_dirs * 8 > opt_size) return "damaged PE header";
    for (uint32_t i = 0; i < pe->n_dirs; i++) {
        pe->dir_rva[i] = rd32(pe->opt + 112 + i * 8);
        pe->dir_size[i] = rd32(pe->opt + 116 + i * 8);
    }
    return 0;
}

// exwin itself is low in memory with its heap above it, exs's mmap area is
// at 0x1000_0000_0000 and the stack at the top: Windows programs' usual
// 0x1_4000_0000 (and DLLs' 0x1_8000_0000) are free.
static int range_free(uint64_t base, uint64_t size) {
    uint64_t hi = (uint64_t)sbrk(0) + (256ull << 20); // room for our heap to grow
    if (base < hi) return 0;
    if (base < 0x10000 || base + size > 0x00007F0000000000ull) return 0;
    if (base + size > 0x100000000000ull && base < 0x200000000000ull) return 0; // exs's mmap area
    for (struct module *m = modules; m; m = m->next) // nor over a module already loaded
        if (!m->exports && base < (uint64_t)m->base + m->size && base + size > (uint64_t)m->base) return 0;
    return 1;
}

static void apply_relocs(struct pe *pe, uint8_t *img, uint64_t size, int64_t delta) {
    uint32_t rva = pe->dir_rva[5], len = pe->dir_size[5];
    if (!delta || !rva) return;
    uint32_t pos = 0;
    while (pos + 8 <= len) {
        uint32_t page = rd32(img + rva + pos), bsize = rd32(img + rva + pos + 4);
        if (bsize < 8) break;
        for (uint32_t i = 8; i + 2 <= bsize; i += 2) {
            uint16_t e = rd16(img + rva + pos + i);
            uint32_t at = page + (e & 0xFFF);
            if (at + 8 > size) continue;
            switch (e >> 12) {
            case 10: { // DIR64
                uint64_t v;
                memcpy(&v, img + at, 8);
                v += delta;
                memcpy(img + at, &v, 8);
                break;
            }
            case 3: { // HIGHLOW
                uint32_t v;
                memcpy(&v, img + at, 4);
                v += (uint32_t)delta;
                memcpy(img + at, &v, 4);
                break;
            }
            default:
                break;
            }
        }
        pos += bsize;
    }
}

void *module_export(struct module *m, const char *name, int ordinal) {
    if (m->exports) {
        if (!name) return 0;
        void *p = lookup_builtin(m->name, name);
        return p;
    }
    uint8_t *img = m->base;
    struct pe pe = {img, m->size, 0, 0, {0}, {0}};
    if (parse_pe(&pe) || !pe.dir_rva[0]) return 0;
    const uint8_t *ed = img + pe.dir_rva[0];
    uint32_t ord_base = rd32(ed + 16), n_funcs = rd32(ed + 20), n_names = rd32(ed + 24);
    const uint8_t *funcs = img + rd32(ed + 28), *names = img + rd32(ed + 32), *ords = img + rd32(ed + 36);
    int64_t idx = -1;
    if (name) {
        for (uint32_t i = 0; i < n_names; i++)
            if (!strcmp((const char *)img + rd32(names + i * 4), name)) {
                idx = rd16(ords + i * 2);
                break;
            }
    } else {
        idx = ordinal - (int)ord_base;
    }
    if (idx < 0 || idx >= n_funcs) return 0;
    uint32_t rva = rd32(funcs + idx * 4);
    if (!rva) return 0;
    if (rva >= pe.dir_rva[0] && rva < pe.dir_rva[0] + pe.dir_size[0]) {
        // a forwarder: "OTHERDLL.Function"
        char fwd[256];
        snprintf(fwd, sizeof(fwd), "%s", (const char *)img + rva);
        char *dot = strchr(fwd, '.');
        if (!dot) return 0;
        *dot = 0;
        struct module *o = load_library(fwd);
        if (!o) return 0;
        if (dot[1] == '#') return module_export(o, 0, atoi(dot + 2));
        return module_export(o, dot + 1, 0);
    }
    return img + rva;
}

static void *resolve_import(const char *dll, const char *name, int ordinal) {
    struct module *m = load_library(dll);
    void *p = 0;
    if (m) p = module_export(m, name, ordinal);
    if (!p) {
        char ord[16];
        if (!name) snprintf(ord, sizeof(ord), "#%d", ordinal);
        if (verbose) fprintf(stderr, "exwin: %s!%s missing\n", dll, name ? name : ord);
        p = unimplemented_stub(dll, name ? name : ord);
    }
    return p;
}

static void resolve_imports(struct pe *pe, uint8_t *img) {
    uint32_t rva = pe->dir_rva[1];
    if (verbose > 1) fprintf(stderr, "exwin: imports at %#x, delay imports at %#x\n", rva, pe->n_dirs > 13 ? pe->dir_rva[13] : 0);
    if (rva)
        for (const uint8_t *d = img + rva; rd32(d + 12); d += 20) {
            const char *dll = (const char *)img + rd32(d + 12);
            uint32_t ilt = rd32(d) ? rd32(d) : rd32(d + 16), iat = rd32(d + 16);
            for (uint32_t i = 0;; i++) {
                uint64_t e = rd64(img + ilt + i * 8);
                if (!e) break;
                void *p = e >> 63 ? resolve_import(dll, 0, e & 0xFFFF)
                                  : resolve_import(dll, (const char *)img + (e & 0x7FFFFFFF) + 2, 0);
                memcpy(img + iat + i * 8, &p, 8);
            }
        }
    // delay-loaded imports: resolved now, as if they had been called
    rva = pe->n_dirs > 13 ? pe->dir_rva[13] : 0;
    if (rva)
        for (const uint8_t *d = img + rva; rd32(d + 4); d += 32) {
            const char *dll = (const char *)img + rd32(d + 4);
            uint32_t iat = rd32(d + 12), int_ = rd32(d + 16), hmod = rd32(d + 8);
            struct module *m = load_library(dll);
            if (hmod && m) memcpy(img + hmod, &m->base, 8);
            for (uint32_t i = 0;; i++) {
                uint64_t e = rd64(img + int_ + i * 8);
                if (!e) break;
                void *p = e >> 63 ? resolve_import(dll, 0, e & 0xFFFF)
                                  : resolve_import(dll, (const char *)img + (e & 0x7FFFFFFF) + 2, 0);
                memcpy(img + iat + i * 8, &p, 8);
            }
        }
}

static int tls_next;

static void setup_tls(struct module *m, struct pe *pe, uint8_t *img) {
    uint32_t rva = pe->dir_rva[9];
    if (!rva) return;
    const uint8_t *d = img + rva;
    uint64_t start = rd64(d), end = rd64(d + 8), index_va = rd64(d + 16);
    if (tls_next >= TLS_MODULES) die("too many modules with thread-local storage%s%s", "", "");
    m->tls_index = tls_next++;
    m->tls_template = (void *)start;
    m->tls_size = end - start;
    m->tls_zero = rd32(d + 32);
    m->tls_callbacks = rd64(d + 24);
    if (index_va) *(uint32_t *)index_va = m->tls_index;
}

static struct module *load_pe(const char *path, const char *name, int is_exe) {
    struct pe pe = {0};
    pe.file = read_file(path, &pe.file_size);
    if (!pe.file) return 0;
    const char *err = parse_pe(&pe);
    if (err) die("%s: %s", path, err);
    const uint8_t *opt = pe.opt;
    uint64_t image_base = rd64(opt + 24);
    uint32_t size_of_image = rd32(opt + 56), size_of_headers = rd32(opt + 60);
    uint64_t size = (size_of_image + 0xFFF) & ~0xFFFull;

    // At its preferred address if that is free, anywhere else with relocations.
    uint8_t *img = mmap((void *)image_base, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS,
                        -1, 0); // a hint: Linux takes it if it can, exs maps where it likes
    if (img != MAP_FAILED && img != (uint8_t *)image_base) {
        munmap(img, size);
        img = MAP_FAILED;
    }
    if (img == MAP_FAILED && range_free(image_base, size))
        img = mmap((void *)image_base, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (verbose) fprintf(stderr, "exwin: %s: %s its base %#llx\n", path, img == MAP_FAILED ? "moved from" : "at",
                         (unsigned long long)image_base);
    if (img == MAP_FAILED) {
        if (!pe.dir_rva[5]) die("%s: cannot load at %s and has no relocations", path, "its base address");
        img = mmap(0, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (img == MAP_FAILED) die("%s: out of memory%s", path, "");
    }
    memcpy(img, pe.file, size_of_headers < pe.file_size ? size_of_headers : pe.file_size);
    const uint8_t *coff = opt - 20;
    uint16_t nsec = rd16(coff + 2), opt_size = rd16(coff + 16);
    const uint8_t *sec = opt + opt_size;
    for (int i = 0; i < nsec; i++, sec += 40) {
        uint32_t vsize = rd32(sec + 8), va = rd32(sec + 12), raw = rd32(sec + 16), ptr = rd32(sec + 20);
        if (raw > vsize && vsize) raw = vsize;
        if (va >= size) continue;
        if (va + raw > size) raw = size - va;
        if (ptr + raw > pe.file_size) raw = ptr < pe.file_size ? pe.file_size - ptr : 0;
        if (raw) memcpy(img + va, pe.file + ptr, raw);
    }
    free(pe.file); // the directories are read from the mapped image from now on
    struct pe mapped = {img, size, 0, 0, {0}, {0}};
    if (parse_pe(&mapped)) die("%s: the headers do not fit in the image%s", path, "");

    struct module *m = add_module(name);
    snprintf(m->path, sizeof(m->path), "%s", path);
    m->base = img;
    m->size = size;
    m->entry = rd32(mapped.opt + 16);
    m->is_dll = !is_exe;
    if (is_exe) {
        main_module = m;
        the_peb.image_base = img;
    }
    apply_relocs(&mapped, img, size, (int64_t)((uint64_t)img - image_base));
    setup_tls(m, &mapped, img);
    if (verbose) fprintf(stderr, "exwin: %s: relocated, resolving imports\n", path);
    resolve_imports(&mapped, img);
    if (verbose) fprintf(stderr, "exwin: loaded %s at %llx\n", path, (unsigned long long)(uintptr_t)img);
    return m;
}

// The directories a DLL is looked for in, as Windows does: the program's own
// directory, then the current one, then WINDLLPATH (colon separated).
static struct module *load_dll_file(const char *name) {
    char dir[256], path[512];
    snprintf(dir, sizeof(dir), "%s", exe_path);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    else snprintf(dir, sizeof(dir), ".");
    const char *base = base_name(name);
    const char *dirs[3] = {dir, ".", getenv("WINDLLPATH")};
    for (int i = 0; i < 3; i++) {
        if (!dirs[i]) continue;
        char list[512];
        snprintf(list, sizeof(list), "%s", dirs[i]);
        for (char *d = strtok(list, ":"); d; d = strtok(0, ":")) {
            snprintf(path, sizeof(path), "%s/%s", d, base);
            if (access(path, R_OK) == 0) return load_pe(path, name, 0);
            // FAT and ext names differ in case from what the program asks for
            char low[256];
            snprintf(low, sizeof(low), "%s", base);
            lower(low);
            snprintf(path, sizeof(path), "%s/%s", d, low);
            if (access(path, R_OK) == 0) return load_pe(path, name, 0);
        }
    }
    return 0;
}

struct module *load_library(const char *name) {
    struct module *m = find_module(name);
    if (m) return m;
    char n[64];
    norm_name(n, sizeof(n), name);
    const struct export *t = builtin_table(n);
    if (t) {
        m = add_module(n);
        m->exports = t;
        m->base = (uint8_t *)m; // a handle that is unique to it
        return m;
    }
    if (strchr(name, '/') || strchr(name, '\\')) {
        char *p = win_path(name);
        m = load_pe(p, name, 0);
        free(p);
        return m;
    }
    return load_dll_file(name);
}

// --- starting ---

typedef BOOL(WINAPI *dllmain_fn)(void *, DWORD, void *);
typedef void(WINAPI *tls_cb)(void *, DWORD, void *);

static void run_tls_callbacks(struct module *m, DWORD reason) {
    if (!m->tls_callbacks) return;
    for (tls_cb *cb = (tls_cb *)m->tls_callbacks; *cb; cb++) (*cb)(m->base, reason, 0);
}

// DLLs first (those loaded last depend on nothing loaded after them), then
// the program's own TLS callbacks.
void attach_modules(void) {
    struct module *order[256];
    int n = 0;
    for (struct module *m = modules; m && n < 256; m = m->next) order[n++] = m;
    for (int i = n - 1; i >= 0; i--) {
        struct module *m = order[i];
        if (m->exports || m->attached) continue;
        m->attached = 1;
        run_tls_callbacks(m, 1);
        if (m->is_dll && m->entry) {
            dllmain_fn f = (dllmain_fn)(m->base + m->entry);
            if (!f(m->base, 1, 0)) die("%s: its DllMain failed%s", m->path, "");
        }
    }
}

// Runs fn on a stack of its own (asm.S), as Windows' stack reserve asks.
extern int call_on_stack(void *fn, void *stack_top);

static void usage(void) {
    fprintf(stderr,
            "usage: exwin [-v] program.exe [arguments...]\n"
            "       exwin --imports program.exe   list what it imports and what exwin has\n"
            "Runs a 64-bit Windows console program on exs.\n");
    exit(2);
}

static int list_imports(const char *path) {
    // load it, so the DLLs it brings are read too, but don't run it
    exe_path = path;
    struct module *m = load_pe(path, base_name(path), 1);
    if (!m) {
        fprintf(stderr, "exwin: %s: %s\n", path, strerror(errno));
        return 1;
    }
    struct pe pe = {m->base, m->size, 0, 0, {0}, {0}};
    parse_pe(&pe);
    int missing = 0, total = 0;
    for (struct module *mm = modules; mm; mm = mm->next) {
        if (mm->exports) continue;
        struct pe p = {mm->base, mm->size, 0, 0, {0}, {0}};
        parse_pe(&p);
        if (!p.dir_rva[1]) continue;
        for (const uint8_t *d = mm->base + p.dir_rva[1]; rd32(d + 12); d += 20) {
            const char *dll = (const char *)mm->base + rd32(d + 12);
            uint32_t ilt = rd32(d) ? rd32(d) : rd32(d + 16);
            struct module *dm = find_module(dll);
            printf("%s%s:\n", dll, dm && dm->exports ? " (built in)" : dm ? " (DLL file)" : " (not found)");
            for (uint32_t i = 0;; i++) {
                uint64_t e = rd64(mm->base + ilt + i * 8);
                if (!e) break;
                const char *name = e >> 63 ? 0 : (const char *)mm->base + (e & 0x7FFFFFFF) + 2;
                void *p = dm ? module_export(dm, name, e & 0xFFFF) : 0;
                total++;
                if (!p) missing++;
                if (name) printf("  %s %s\n", p ? "ok     " : "MISSING", name);
                else printf("  %s #%d\n", p ? "ok     " : "MISSING", (int)(e & 0xFFFF));
            }
        }
    }
    printf("%d of %d imports present\n", total - missing, total);
    return missing ? 1 : 0;
}

int main(int argc, char **argv) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-v")) verbose++;
        else if (!strcmp(argv[i], "--imports") && i + 1 < argc) return list_imports(argv[i + 1]);
        else usage();
    }
    if (i >= argc) usage();
    exe_path = argv[i];
    win_argc = argc - i;
    win_argv = argv + i;

    size_t sz;
    uint8_t *probe = read_file(exe_path, &sz);
    if (!probe) {
        fprintf(stderr, "exwin: %s: %s\n", exe_path, strerror(errno ? errno : ENOENT));
        return 127;
    }
    struct pe pe = {probe, sz, 0, 0, {0}, {0}};
    const char *err = parse_pe(&pe);
    if (err) die("%s: %s", exe_path, err);
    uint16_t subsystem = rd16(pe.opt + 68);
    uint64_t reserve = rd64(pe.opt + 72);
    free(probe);
    if (subsystem == 2 && verbose)
        fprintf(stderr, "exwin: %s is a GUI program; windows are not supported yet, only its console output\n",
                exe_path);

    crt_init();
    struct module *m = load_pe(exe_path, base_name(exe_path), 1);
    if (!m) die("%s: cannot load%s", exe_path, "");

    // the program's stack: what it asks for, between 1 and 64 MiB
    if (reserve < (1u << 20)) reserve = 1u << 20;
    if (reserve > (64u << 20)) reserve = 64u << 20;
    uint8_t *stack = mmap(0, reserve, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack == MAP_FAILED) die("no memory for the program's stack%s%s", "", "");
    struct teb *t = teb_new(stack + reserve, stack);
    if (!t) die("out of memory%s%s", "", "");
    teb_set(t);
    tls_init_thread(t);
    attach_modules();
    if (verbose) fprintf(stderr, "exwin: starting %s at %p\n", exe_path, (void *)(m->base + m->entry));
    int code = call_on_stack(m->base + m->entry, stack + reserve - 64);
    win_exit(code);
}
