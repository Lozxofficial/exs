// Loads ELF64 programs into a new address space and builds the initial stack
// the System V x86_64 ABI (and Linux's libc start code) expects:
//   argc, argv[], NULL, envp[], NULL, auxv pairs, AT_NULL, then the strings.
// Static executables start at their entry point. Position-independent ones
// (ET_DYN) are placed at a base address as Linux places them, and a program
// with a PT_INTERP (a dynamically linked one) starts in that interpreter,
// glibc's or musl's ld.so, loaded beside it, which then maps the libraries
// itself. "#!" scripts run under the interpreter their first line names,
// and Windows programs (an "MZ" header) under /usr/bin/exwin.
#include "proc/sched.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/uaccess.h"
#include "mm/mm.h"
#include <elf.h>

#define USER_STACK_TOP 0x00007FFFFFFFF000ULL
#define USER_STACK_PAGES 128 // 512 KiB, mapped up front until demand paging exists
#define MAX_ARGS 256

// Where position-independent programs go (Linux's ELF_ET_DYN_BASE), and
// their interpreter: below the stack, far from mmap's area at 0x1000_0000_0000.
#define PIE_BASE 0x0000555555554000ULL
#define INTERP_BASE 0x00007F0000000000ULL

#define AT_NULL 0
#define AT_PHDR 3
#define AT_PHENT 4
#define AT_PHNUM 5
#define AT_PAGESZ 6
#define AT_BASE 7
#define AT_FLAGS 8
#define AT_ENTRY 9
#define AT_UID 11
#define AT_EUID 12
#define AT_GID 13
#define AT_EGID 14
#define AT_PLATFORM 15
#define AT_HWCAP 16
#define AT_CLKTCK 17
#define AT_SECURE 23
#define AT_RANDOM 25
#define AT_HWCAP2 26
#define AT_EXECFN 31

// Maps (or widens the permissions of) the user page containing va.
static int ensure_page(uint64_t pml4, uint64_t va, bool write, bool exec) {
    uint64_t flags, phys = vmm_translate(pml4, va, &flags);
    uint64_t want = PTE_U | (write ? PTE_W : 0) | (exec ? 0 : PTE_NX);
    if (phys) {
        if (write) flags |= PTE_W;
        if (exec) flags &= ~PTE_NX;
        return vmm_map(pml4, va, PAGE_DOWN(phys), flags) ? 0 : -ENOMEM;
    }
    phys = pmm_alloc();
    if (!phys) return -ENOMEM;
    if (!vmm_map(pml4, va, phys, want)) {
        pmm_free(phys);
        return -ENOMEM;
    }
    return 0;
}

// Copies into an address space that is not necessarily the active one.
static void poke(uint64_t pml4, uint64_t va, const void *src, uint64_t len) {
    const uint8_t *s = src;
    while (len) {
        uint64_t phys = vmm_translate(pml4, va, 0);
        uint64_t chunk = PAGE_SIZE - (va & 0xFFF);
        if (chunk > len) chunk = len;
        memcpy(P2V(phys), s, chunk);
        vmm_sync_code(P2V(phys), chunk);
        va += chunk;
        s += chunk;
        len -= chunk;
    }
}

static int read_whole_file(const char *path, uint8_t **out, uint64_t *size) {
    struct file *f;
    struct process *p = thread_current()->proc;
    int err = vfs_open(path, O_RDONLY, p ? p->cwd : 0, &f);
    if (err) return err;
    if (f->vn->type != VREG) {
        file_put(f);
        return -EACCES;
    }
    uint64_t n = f->vn->size;
    uint8_t *buf = kmalloc(n ? n : 1);
    if (!buf) {
        file_put(f);
        return -ENOMEM;
    }
    int64_t got = file_read(f, buf, n);
    file_put(f);
    if (got != (int64_t)n) {
        kfree(buf);
        return -EIO;
    }
    *out = buf;
    *size = n;
    return 0;
}

// Where a program (or interpreter) ended up: its load bias, entry point,
// program headers and the end of its highest segment.
struct loaded {
    uint64_t bias, entry, phdr, phnum, end;
};

static int check_header(const uint8_t *img, uint64_t size) {
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)img;
    if (size < sizeof(*eh) || eh->e_magic != ELF_MAGIC || eh->e_class != ELFCLASS64 ||
        eh->e_data != ELFDATA2LSB || eh->e_machine != EM_NATIVE || (eh->e_type != ET_EXEC && eh->e_type != ET_DYN))
        return -ENOEXEC;
    if (eh->e_phentsize != sizeof(Elf64_Phdr) || eh->e_phoff + (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) > size)
        return -ENOEXEC;
    return 0;
}

// Maps every PT_LOAD segment at its address plus `bias` (0 for ET_EXEC).
static int load_segments(uint64_t pml4, const uint8_t *img, uint64_t size, uint64_t bias, struct loaded *out) {
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)img;
    uint64_t end = 0, phdr = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(img + eh->e_phoff) + i;
        if (ph->p_type == PT_PHDR) phdr = ph->p_vaddr + bias;
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_offset + ph->p_filesz > size || ph->p_filesz > ph->p_memsz) return -ENOEXEC;
        uint64_t start = ph->p_vaddr + bias, stop = start + ph->p_memsz;
        if (stop > USER_TOP || stop < start || start < PAGE_SIZE) return -ENOEXEC;
        if (!phdr && ph->p_offset <= eh->e_phoff && eh->e_phoff < ph->p_offset + ph->p_filesz)
            phdr = start + (eh->e_phoff - ph->p_offset);

        for (uint64_t va = PAGE_DOWN(start); va < stop; va += PAGE_SIZE) {
            int err = ensure_page(pml4, va, ph->p_flags & PF_W, ph->p_flags & PF_X);
            if (err) return err;
        }
        poke(pml4, start, img + ph->p_offset, ph->p_filesz); // the rest is already zero
        if (stop > end) end = stop;
    }
    if (!end) return -ENOEXEC;
    *out = (struct loaded){bias, eh->e_entry + bias, phdr, eh->e_phnum, PAGE_UP(end)};
    return 0;
}

// The PT_INTERP path of a dynamically linked program, or "" for none.
static int interp_path(const uint8_t *img, uint64_t size, char *out, uint64_t max) {
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)img;
    out[0] = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(img + eh->e_phoff) + i;
        if (ph->p_type != PT_INTERP) continue;
        if (ph->p_filesz < 2 || ph->p_filesz > max || ph->p_offset + ph->p_filesz > size) return -ENOEXEC;
        memcpy(out, img + ph->p_offset, ph->p_filesz);
        if (out[ph->p_filesz - 1]) return -ENOEXEC; // must end in a NUL
    }
    return 0;
}

#if defined(__aarch64__)
// AT_HWCAP on ARM: FP and Advanced SIMD (every ARMv8-A core exs runs on).
static uint64_t hwcap(void) { return (1 << 0) | (1 << 1); }
#else
// The CPU feature bits programs read from AT_HWCAP (CPUID leaf 1, EDX).
static uint64_t hwcap(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    return d;
}
#endif

static int build_stack(uint64_t pml4, char *const argv[], char *const envp[], const char *execfn,
                       const struct loaded *prog, uint64_t interp_base, uint64_t *sp_out) {
    for (uint64_t i = 1; i <= USER_STACK_PAGES; i++) {
        int err = ensure_page(pml4, USER_STACK_TOP - i * PAGE_SIZE, true, false);
        if (err) return err;
    }
    int argc = 0, envc = 0;
    while (argv && argv[argc]) argc++;
    while (envp && envp[envc]) envc++;
    if (argc + envc > MAX_ARGS) return -E2BIG;

    uint64_t sp = USER_STACK_TOP;
    uint64_t argv_va[MAX_ARGS], envp_va[MAX_ARGS];
    uint64_t limit = USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE / 2; // strings may use half
    for (int i = envc - 1; i >= 0; i--) {
        uint64_t n = strlen(envp[i]) + 1;
        sp -= n;
        if (sp < limit) return -E2BIG;
        poke(pml4, sp, envp[i], n);
        envp_va[i] = sp;
    }
    for (int i = argc - 1; i >= 0; i--) {
        uint64_t n = strlen(argv[i]) + 1;
        sp -= n;
        if (sp < limit) return -E2BIG;
        poke(pml4, sp, argv[i], n);
        argv_va[i] = sp;
    }
    uint64_t n = strlen(execfn) + 1; // AT_EXECFN: the path execve was given
    sp -= n;
    if (sp < limit) return -E2BIG;
    poke(pml4, sp, execfn, n);
    uint64_t execfn_va = sp;
    sp -= sizeof("x86_64");
    poke(pml4, sp, "x86_64", sizeof("x86_64"));
    uint64_t platform_va = sp;
    // 16 "random" bytes for AT_RANDOM (stack protector / pointer guard seeds)
    sp = (sp - 16) & ~15ULL;
    uint64_t rnd[2] = {timer_ticks() * 0x9E3779B97F4A7C15ULL, (uint64_t)sp ^ 0xC2B2AE3D27D4EB4FULL};
    poke(pml4, sp, rnd, 16);
    uint64_t random_va = sp;

    uint64_t aux[] = {AT_PHDR, prog->phdr, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, prog->phnum,
                      AT_PAGESZ, PAGE_SIZE, AT_BASE, interp_base, AT_FLAGS, 0, AT_ENTRY, prog->entry,
                      AT_UID, 0, AT_EUID, 0, AT_GID, 0, AT_EGID, 0, AT_SECURE, 0,
                      AT_HWCAP, hwcap(), AT_HWCAP2, 0, AT_CLKTCK, 100, AT_PLATFORM, platform_va,
                      AT_RANDOM, random_va, AT_EXECFN, execfn_va, AT_NULL, 0};
    uint64_t words = 1 + argc + 1 + envc + 1 + ARRAY_LEN(aux);
    sp -= words * 8;
    sp &= ~15ULL; // argc must sit on a 16-byte boundary
    uint64_t w = sp;
    uint64_t v = argc;
    poke(pml4, w, &v, 8), w += 8;
    for (int i = 0; i < argc; i++) poke(pml4, w, &argv_va[i], 8), w += 8;
    v = 0;
    poke(pml4, w, &v, 8), w += 8;
    for (int i = 0; i < envc; i++) poke(pml4, w, &envp_va[i], 8), w += 8;
    poke(pml4, w, &v, 8), w += 8;
    poke(pml4, w, aux, sizeof(aux));
    *sp_out = sp;
    return 0;
}

#define MAX_INTERP 256

#define MAX_SCRIPT_ARGS 256
#define MAX_SCRIPT_DEPTH 4 // "#!" interpreters that are scripts themselves, as on Linux

// A "#!interpreter [arg]" script: runs the interpreter with the script's
// path in place of argv[0] (the interpreter's own argv[0] being its path).
static int load_script(const char *path, const uint8_t *img, uint64_t size, char *const argv[],
                       char *const envp[], int depth, uint64_t *pml4_out, uint64_t *entry, uint64_t *sp,
                       uint64_t *brk);

static int load_under(const char *interp, const char *arg, const char *path, char *const argv[],
                      char *const envp[], int depth, uint64_t *pml4_out, uint64_t *entry, uint64_t *sp,
                      uint64_t *brk);

// Windows programs ("MZ" at the start) run under the compat package's loader,
// as Linux's binfmt_misc hands them to Wine
#define WINDOWS_LOADER "/usr/bin/exwin"

static int load(const char *path, char *const argv[], char *const envp[], int depth, uint64_t *pml4_out,
                uint64_t *entry, uint64_t *sp, uint64_t *brk) {
    uint8_t *img, *interp_img = 0;
    uint64_t size, interp_size = 0;
    int err = read_whole_file(path, &img, &size);
    if (err) return err;
    if (size >= 2 && img[0] == '#' && img[1] == '!') {
        err = load_script(path, img, size, argv, envp, depth, pml4_out, entry, sp, brk);
        kfree(img);
        return err;
    }
    if (size >= 64 && img[0] == 'M' && img[1] == 'Z') {
        kfree(img);
        if (depth >= MAX_SCRIPT_DEPTH) return -ELOOP;
        err = load_under(WINDOWS_LOADER, 0, path, argv, envp, depth, pml4_out, entry, sp, brk);
        if (err == -ENOENT) {
            kprintf("exec %s: a Windows program; install the compat package (pkg install compat)\n", path);
            err = -ENOEXEC;
        }
        return err;
    }
    char interp[MAX_INTERP];
    if (!(err = check_header(img, size))) err = interp_path(img, size, interp, sizeof(interp));
    if (!err && interp[0]) { // a dynamically linked program: its ld.so comes too
        err = read_whole_file(interp, &interp_img, &interp_size);
        if (err == -ENOENT) kprintf("exec %s: no interpreter %s\n", path, interp);
        if (!err) err = check_header(interp_img, interp_size);
        if (!err && ((const Elf64_Ehdr *)interp_img)->e_type != ET_DYN) err = -ENOEXEC;
    }
    uint64_t pml4 = 0;
    if (!err && !(pml4 = vmm_new_space())) err = -ENOMEM;

    struct loaded prog, ld = {0};
    if (!err) {
        bool pie = ((const Elf64_Ehdr *)img)->e_type == ET_DYN;
        err = load_segments(pml4, img, size, pie ? PIE_BASE : 0, &prog);
    }
    if (!err && interp_img) err = load_segments(pml4, interp_img, interp_size, INTERP_BASE, &ld);
    if (!err) err = build_stack(pml4, argv, envp, path, &prog, ld.bias, sp);
    if (!err) {
        *entry = interp_img ? ld.entry : prog.entry;
        *brk = prog.end;
    }
    kfree(img);
    kfree(interp_img);
    if (err) {
        if (pml4) vmm_free_space(pml4);
        return err;
    }
    *pml4_out = pml4;
    return 0;
}

static int load_script(const char *path, const uint8_t *img, uint64_t size, char *const argv[],
                       char *const envp[], int depth, uint64_t *pml4_out, uint64_t *entry, uint64_t *sp,
                       uint64_t *brk) {
    if (depth >= MAX_SCRIPT_DEPTH) return -ELOOP;
    // The first line, up to MAX_INTERP bytes: "#!" interpreter, then one optional argument.
    char line[MAX_INTERP];
    uint64_t n = 0;
    for (uint64_t i = 2; i < size && img[i] != '\n'; i++) {
        if (n == sizeof(line) - 1) return -ENOEXEC;
        line[n++] = img[i];
    }
    line[n] = 0;
    char *s = line;
    while (*s == ' ' || *s == '\t') s++;
    char *interp = s;
    while (*s && *s != ' ' && *s != '\t') s++;
    char *arg = 0;
    if (*s) {
        *s++ = 0;
        while (*s == ' ' || *s == '\t') s++;
        if (*s) arg = s; // the rest of the line, trailing blanks dropped, is a single argument
        for (char *e = s + strlen(s); e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r');) *--e = 0;
    }
    for (char *e = interp + strlen(interp); e > interp && e[-1] == '\r';) *--e = 0;
    if (!*interp) return -ENOEXEC;
    return load_under(interp, arg, path, argv, envp, depth, pml4_out, entry, sp, brk);
}

// Runs interp [arg] path argv[1]...
static int load_under(const char *interp, const char *arg, const char *path, char *const argv[],
                      char *const envp[], int depth, uint64_t *pml4_out, uint64_t *entry, uint64_t *sp,
                      uint64_t *brk) {
    char **nargv = kmalloc(MAX_SCRIPT_ARGS * sizeof(char *));
    if (!nargv) return -ENOMEM;
    int k = 0;
    nargv[k++] = (char *)interp;
    if (arg) nargv[k++] = (char *)arg;
    nargv[k++] = (char *)path;
    for (int i = 1; argv && argv[0] && argv[i]; i++) {
        if (k == MAX_SCRIPT_ARGS - 1) {
            kfree(nargv);
            return -E2BIG;
        }
        nargv[k++] = argv[i];
    }
    nargv[k] = 0;
    int err = load(interp, nargv, envp, depth + 1, pml4_out, entry, sp, brk);
    kfree(nargv);
    return err;
}

int elf_load(const char *path, char *const argv[], char *const envp[], uint64_t *pml4_out, uint64_t *entry,
             uint64_t *sp, uint64_t *brk) {
    return load(path, argv, envp, 0, pml4_out, entry, sp, brk);
}
