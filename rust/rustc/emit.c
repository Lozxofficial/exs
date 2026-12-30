// The executable: the prelinked runtime (rt.elf: the Rust runtime, the exs
// C library and crt0) with the compiled code appended as two more segments,
// read-only code and data, and zeroed static variables. The runtime's
// `__rust_entry` pointer is patched to the program's entry function.
#include <stdlib.h>
#include <string.h>
#include "rustc.h"

typedef struct {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} Ehdr;

typedef struct {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} Phdr;

typedef struct {
    uint32_t name, type;
    uint64_t flags, addr, offset, size;
    uint32_t link, info;
    uint64_t addralign, entsize;
} Shdr;

typedef struct {
    uint32_t name;
    uint8_t info, other;
    uint16_t shndx;
    uint64_t value, size;
} Sym;

enum { PT_LOAD_ = 1, PT_PHDR_ = 6, SHT_SYMTAB_ = 2 };

static uint8_t *rt;
static size_t rtlen;
static Shdr *shdrs;
static int nsh;
static Sym *syms;
static int nsyms;
static const char *strtab;

static void load_rt(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) fatal("cannot open the Rust runtime %s (is the rust package installed?)", path);
    Buf b = {0};
    char tmp[65536];
    size_t k;
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, k);
    fclose(f);
    rt = (uint8_t *)b.s;
    rtlen = b.len;
    Ehdr *eh = (Ehdr *)rt;
    if (rtlen < sizeof(Ehdr) || memcmp(eh->ident, "\177ELF", 4)) fatal("%s is not an ELF file", path);
    shdrs = (Shdr *)(rt + eh->shoff);
    nsh = eh->shnum;
    for (int i = 0; i < nsh; i++) {
        if (shdrs[i].type == SHT_SYMTAB_) {
            syms = (Sym *)(rt + shdrs[i].offset);
            nsyms = shdrs[i].size / sizeof(Sym);
            strtab = (const char *)(rt + shdrs[shdrs[i].link].offset);
        }
    }
    if (!syms) fatal("%s has no symbol table", path);
}

static Sym *find_sym(const char *name) {
    Sym *weak = NULL;
    for (int i = 0; i < nsyms; i++) {
        Sym *s = &syms[i];
        if (s->shndx == 0) continue;
        if (strcmp(strtab + s->name, name)) continue;
        int bind = s->info >> 4;
        if (bind == 1) return s;  // global
        if (!weak) weak = s;
    }
    return weak;
}

static uint64_t sym_addr(const char *name) {
    Sym *s = find_sym(name);
    if (!s) fatal("the C function `%s` is not in the runtime", name);
    return s->value;
}

static int64_t file_off_of(uint64_t vaddr) {
    for (int i = 0; i < nsh; i++) {
        Shdr *s = &shdrs[i];
        if (s->addr && vaddr >= s->addr && vaddr < s->addr + s->size) {
            if (s->type == 8) fatal("internal error: patching a .bss symbol");
            return s->offset + (vaddr - s->addr);
        }
    }
    fatal("internal error: address %llx is in no section", (unsigned long long)vaddr);
}

extern List instances;
typedef struct BlobFix {
    int blob;
    int64_t off;
    int inst;
} BlobFix;
extern BlobFix *blob_fixes;
extern int nblob_fixes;

static uint64_t align_up(uint64_t x, uint64_t a) { return (x + a - 1) / a * a; }

int emit_program(const char *rt_path, const char *out_path, Instance *entry) {
    load_rt(rt_path);
    (void)entry;
    Ehdr *eh = (Ehdr *)rt;
    Phdr *ph = (Phdr *)(rt + eh->phoff);
    uint64_t vend = 0;
    for (int i = 0; i < eh->phnum; i++)
        if (ph[i].type == PT_LOAD_ && ph[i].vaddr + ph[i].memsz > vend) vend = ph[i].vaddr + ph[i].memsz;
    // code
    MCode mc = {0};
    mc.nfn = instances.len;
    mc.fn_off = xmalloc((mc.nfn + 2) * sizeof(int));
    for (int i = 0; i < mc.nfn; i++) mc.fn_off[i] = -1;
    int nphdr = eh->phnum + 2;
    int64_t phsize = nphdr * sizeof(Phdr);
    int64_t code_start = align_up(phsize, 16);
    // generate each function; mc offsets are relative to code_start
    for (int i = 0; i < instances.len; i++) {
        Instance *in = instances.items[i];
        if (!in->ir) continue;
        while (mc.len % 16) {
            if (mc.len + 16 > mc.cap) {
                mc.cap = mc.cap ? mc.cap * 2 : 65536;
                mc.code = xrealloc(mc.code, mc.cap);
            }
            mc.code[mc.len++] = 0xCC;
        }
        mc.fn_off[i] = mc.len;
        x86_gen(in->ir, &mc);
    }
    // read-only data after the code
    int64_t data_start = align_up(code_start + mc.len, 16);
    int64_t *blob_off = xmalloc((nblobs + 1) * sizeof(int64_t));
    int64_t p = data_start;
    for (int i = 0; i < nblobs; i++) {
        p = align_up(p, blobs[i].align < 1 ? 1 : blobs[i].align);
        blob_off[i] = p;
        p += blobs[i].len;
    }
    int64_t seg1_size = p;
    uint64_t base1 = align_up(vend, 0x1000) + 0x1000;
    uint64_t foff1 = align_up(rtlen, 0x1000);
    // statics: a zeroed read-write segment
    extern StaticVar *statics;
    extern int nstatics;
    int64_t ssize = 0;
    for (int i = 0; i < nstatics; i++)
        if (statics[i].off + statics[i].size > ssize) ssize = statics[i].off + statics[i].size;
    uint64_t base2 = align_up(base1 + seg1_size, 0x1000) + 0x1000;
    // build segment 1
    uint8_t *seg = xmalloc(seg1_size + 16);
    memcpy(seg + code_start, mc.code, mc.len);
    for (int i = 0; i < nblobs; i++) memcpy(seg + blob_off[i], blobs[i].data, blobs[i].len);
    // fixups (rel32 from the end of the field)
    for (int k = 0; k < mc.nfix; k++) {
        Fixup *fx = &mc.fix[k];
        uint64_t at = base1 + code_start + fx->at;
        uint64_t target;
        switch (fx->kind) {
        case 0:
            if (fx->target >= mc.nfn || mc.fn_off[fx->target] < 0) fatal("internal error: call to a function with no code (%d)", fx->target);
            target = base1 + code_start + mc.fn_off[fx->target];
            break;
        case 1: target = base1 + blob_off[fx->target]; break;
        case 2: target = sym_addr(fx->sym); break;
        default: target = base2 + statics[fx->target].off; break;
        }
        int64_t rel = (int64_t)target - (int64_t)(at + 4);
        if (rel > INT32_MAX || rel < INT32_MIN) fatal("internal error: displacement out of range");
        int32_t r32 = (int32_t)rel;
        memcpy(seg + code_start + fx->at, &r32, 4);
    }
    for (int k = 0; k < nblob_fixes; k++) {
        BlobFix *bf = &blob_fixes[k];
        Instance *in = instances.items[bf->inst];
        if (!in->ir || mc.fn_off[bf->inst] < 0) fatal("internal error: vtable entry with no code");
        uint64_t a = base1 + code_start + mc.fn_off[bf->inst];
        memcpy(seg + blob_off[bf->blob] + bf->off, &a, 8);
    }
    // program headers: the old ones, then the two new segments
    Phdr *nph = (Phdr *)seg;
    memcpy(nph, ph, eh->phnum * sizeof(Phdr));
    for (int i = 0; i < eh->phnum; i++)
        if (nph[i].type == PT_PHDR_) {
            nph[i].offset = foff1;
            nph[i].vaddr = nph[i].paddr = base1;
            nph[i].filesz = nph[i].memsz = phsize;
        }
    Phdr *s1 = &nph[eh->phnum], *s2 = &nph[eh->phnum + 1];
    *s1 = (Phdr){PT_LOAD_, 5, foff1, base1, base1, seg1_size, seg1_size, 0x1000};
    // no file bytes: an offset inside the file (exs checks offset + filesz <= size)
    *s2 = (Phdr){PT_LOAD_, 6, foff1, base2, base2, 0, ssize ? ssize : 8, 0x1000};
    // patch the entry pointer
    uint8_t *out = xmalloc(foff1 + seg1_size + 16);
    memcpy(out, rt, rtlen);
    Ehdr *oeh = (Ehdr *)out;
    oeh->phoff = foff1;
    oeh->phnum = nphdr;
    Sym *ep = find_sym("__rust_entry");
    if (!ep) fatal("the runtime has no __rust_entry");
    extern int entry_func_inst;
    uint64_t entry_addr = base1 + code_start + mc.fn_off[entry_func_inst];
    memcpy(out + file_off_of(ep->value), &entry_addr, 8);
    // EXS_RUSTC_MAP=file: where each function went, for debugging
    const char *mapf = getenv("EXS_RUSTC_MAP");
    if (mapf) {
        FILE *m = fopen(mapf, "w");
        for (int i = 0; m && i < instances.len; i++) {
            Instance *in = instances.items[i];
            if (!in->ir || mc.fn_off[i] < 0) continue;
            fprintf(m, "%llx %s%s%s", (unsigned long long)(base1 + code_start + mc.fn_off[i]), in->kind == INST_CLOSURE ? "{closure in} " : "",
                    in->fn && in->fn->impl ? "<impl>::" : in->fn && in->fn->trait ? "<trait>::" : "", in->fn ? in->fn->name : "?");
            for (int k = 0; k < in->ntargs; k++) fprintf(m, "%s%s", k ? ", " : " [", ty_str(in->targs[k]));
            fprintf(m, "%s", in->ntargs ? "]" : "");
            if (in->fn && in->fn->loc.file) fprintf(m, " @%s:%d", in->fn->loc.file->path, in->fn->loc.line);
            fprintf(m, "\n");
        }
        if (m) fclose(m);
    }
    memcpy(out + foff1, seg, seg1_size);
    FILE *f = fopen(out_path, "wb");
    if (!f) fatal("cannot write %s", out_path);
    if (fwrite(out, 1, foff1 + seg1_size, f) != foff1 + seg1_size) fatal("cannot write %s", out_path);
    fclose(f);
    return 0;
}
