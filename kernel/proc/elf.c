// Loads static ELF64 executables into a new address space and builds the
// initial stack the System V x86_64 ABI (and Linux's libc start code) expects:
//   argc, argv[], NULL, envp[], NULL, auxv pairs, AT_NULL, then the strings.
#include "proc/sched.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/uaccess.h"
#include "mm/mm.h"
#include <elf.h>

#define USER_STACK_TOP 0x00007FFFFFFFF000ULL
#define USER_STACK_PAGES 128 // 512 KiB, mapped up front until demand paging exists
#define MAX_ARGS 256

#define AT_NULL 0
#define AT_PHDR 3
#define AT_PHENT 4
#define AT_PHNUM 5
#define AT_PAGESZ 6
#define AT_ENTRY 9
#define AT_RANDOM 25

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

static int load_segments(uint64_t pml4, const uint8_t *img, uint64_t size, uint64_t *brk,
                         uint64_t *phdr_va) {
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)img;
    if (size < sizeof(*eh) || eh->e_magic != ELF_MAGIC || eh->e_class != ELFCLASS64 ||
        eh->e_data != ELFDATA2LSB || eh->e_machine != EM_X86_64 || eh->e_type != ET_EXEC)
        return -ENOEXEC;
    if (eh->e_phoff + (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) > size) return -ENOEXEC;

    uint64_t end = 0;
    *phdr_va = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(img + eh->e_phoff) + i;
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_offset + ph->p_filesz > size || ph->p_filesz > ph->p_memsz) return -ENOEXEC;
        if (ph->p_vaddr + ph->p_memsz > USER_TOP || ph->p_vaddr + ph->p_memsz < ph->p_vaddr)
            return -ENOEXEC;
        if (ph->p_offset <= eh->e_phoff && eh->e_phoff < ph->p_offset + ph->p_filesz)
            *phdr_va = ph->p_vaddr + (eh->e_phoff - ph->p_offset);

        for (uint64_t va = PAGE_DOWN(ph->p_vaddr); va < ph->p_vaddr + ph->p_memsz; va += PAGE_SIZE) {
            int err = ensure_page(pml4, va, ph->p_flags & PF_W, ph->p_flags & PF_X);
            if (err) return err;
        }
        poke(pml4, ph->p_vaddr, img + ph->p_offset, ph->p_filesz); // the rest is already zero
        if (ph->p_vaddr + ph->p_memsz > end) end = ph->p_vaddr + ph->p_memsz;
    }
    if (!end) return -ENOEXEC;
    *brk = PAGE_UP(end);
    return 0;
}

static int build_stack(uint64_t pml4, char *const argv[], char *const envp[], const Elf64_Ehdr *eh,
                       uint64_t phdr_va, uint64_t *sp_out) {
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
    // 16 "random" bytes for AT_RANDOM (stack protector / pointer guard seeds)
    sp = (sp - 16) & ~15ULL;
    uint64_t rnd[2] = {timer_ticks() * 0x9E3779B97F4A7C15ULL, (uint64_t)sp ^ 0xC2B2AE3D27D4EB4FULL};
    poke(pml4, sp, rnd, 16);
    uint64_t random_va = sp;

    uint64_t aux[] = {AT_PHDR, phdr_va, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, eh->e_phnum,
                      AT_PAGESZ, PAGE_SIZE, AT_ENTRY, eh->e_entry, AT_RANDOM, random_va,
                      AT_NULL, 0};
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

int elf_load(const char *path, char *const argv[], char *const envp[], uint64_t *pml4_out,
             uint64_t *entry, uint64_t *sp, uint64_t *brk) {
    uint8_t *img;
    uint64_t size;
    int err = read_whole_file(path, &img, &size);
    if (err) return err;

    uint64_t pml4 = vmm_new_space();
    if (!pml4) {
        kfree(img);
        return -ENOMEM;
    }
    uint64_t phdr_va;
    err = load_segments(pml4, img, size, brk, &phdr_va);
    if (!err) err = build_stack(pml4, argv, envp, (const Elf64_Ehdr *)img, phdr_va, sp);
    if (!err) *entry = ((const Elf64_Ehdr *)img)->e_entry;
    kfree(img);
    if (err) {
        vmm_free_space(pml4);
        return err;
    }
    *pml4_out = pml4;
    return 0;
}
