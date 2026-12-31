// The linker: ELF64 x86-64 relocatable objects and archives in, one static
// executable out, laid out the way exs programs are (image base 0x400000,
// headers in the first segment, code, read-only data, then data and bss).
//
// It pulls archive members in for undefined symbols until nothing more is
// needed, merges every allocated input section into one of a few output
// sections, defines the symbols libc's start code looks for
// (__init_array_start and friends), applies the relocations and writes the
// program headers. Weak definitions give way to strong ones, so inline
// functions and C++ template instances may be defined in several objects.
#include "obj.h"
#include "elf64.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef PT_TLS
#define PT_TLS 7
#endif
#ifndef PT_GNU_STACK
#define PT_GNU_STACK 0x6474e551
#endif

enum { OUT_TEXT, OUT_RODATA, OUT_TDATA, OUT_TBSS, OUT_PREINIT, OUT_INIT, OUT_FINI, OUT_DATA, OUT_GOT, OUT_BSS, NOUT };

typedef struct {
    uint64_t addr, size, align;
    Buf data;
} OutSec;

typedef struct {
    char *name;
    int obj;      // defining object, -1 for linker-defined / none
    int sym;
    int bind;     // BIND_GLOBAL or BIND_WEAK for definitions
    bool defined;
    bool common;
    uint64_t common_size, common_align;
    uint64_t addr;
    bool referenced_strong;
    int got;      // GOT slot + 1, 0 for none
    char *ref_from;
} GSym;

typedef struct {
    GSym *syms;
    int n, cap;
    int *table;   // open addressing over syms indices + 1
    int tcap;
} SymTab;

static uint32_t hash(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static GSym *gsym(SymTab *t, const char *name, bool create) {
    if (t->tcap == 0) {
        t->tcap = 4096;
        t->table = calloc(t->tcap, sizeof(int));
    }
    uint32_t h = hash(name);
    for (uint32_t i = h & (t->tcap - 1);; i = (i + 1) & (t->tcap - 1)) {
        int k = t->table[i];
        if (!k) {
            if (!create) return NULL;
            if (t->n == t->cap) {
                t->cap = t->cap ? t->cap * 2 : 1024;
                t->syms = realloc(t->syms, t->cap * sizeof(GSym));
            }
            GSym *g = &t->syms[t->n++];
            memset(g, 0, sizeof(*g));
            g->name = (char *)name;
            g->obj = -1;
            t->table[i] = t->n;
            if (t->n * 2 > t->tcap) { // grow and rehash
                int ncap = t->tcap * 2;
                int *nt = calloc(ncap, sizeof(int));
                for (int j = 0; j < t->n; j++) {
                    uint32_t x = hash(t->syms[j].name) & (ncap - 1);
                    while (nt[x]) x = (x + 1) & (ncap - 1);
                    nt[x] = j + 1;
                }
                free(t->table);
                t->table = nt;
                t->tcap = ncap;
                return gsym(t, name, false);
            }
            return g;
        }
        if (!strcmp(t->syms[k - 1].name, name)) return &t->syms[k - 1];
    }
}

static void lerror(Linker *l, const char *fmt, ...) {
    if (l->error) return;
    va_list ap;
    va_start(ap, fmt);
    char *msg = NULL;
    vasprintf(&msg, fmt, ap);
    va_end(ap);
    l->error = msg;
}

void link_add_object(Linker *l, Object *o) {
    if (l->nobjs == l->capobjs) {
        l->capobjs = l->capobjs ? l->capobjs * 2 : 16;
        l->objs = realloc(l->objs, l->capobjs * sizeof(Object *));
    }
    l->objs[l->nobjs++] = o;
}

void link_add_archive(Linker *l, Archive *a) {
    if (l->narchives == l->caparchives) {
        l->caparchives = l->caparchives ? l->caparchives * 2 : 8;
        l->archives = realloc(l->archives, l->caparchives * sizeof(Archive *));
    }
    l->archives[l->narchives++] = a;
}

// Enters object i's symbols into the global table.
static void add_symbols(Linker *l, SymTab *t, int i) {
    Object *o = l->objs[i];
    for (int s = 1; s < o->nsyms; s++) {
        ObjSym *os = &o->syms[s];
        if (os->bind == BIND_LOCAL || os->type == SYM_FILE || !os->name[0]) continue;
        GSym *g = gsym(t, os->name, true);
        if (os->sec == SEC_UNDEF) {
            if (os->bind != BIND_WEAK && !g->referenced_strong) {
                g->referenced_strong = true;
                g->ref_from = o->name;
            }
            continue;
        }
        if (os->sec == SEC_COMMON) {
            if (g->defined && !g->common) continue;
            g->defined = g->common = true;
            if (os->size > g->common_size) g->common_size = os->size;
            if (os->value > g->common_align) g->common_align = os->value;
            g->obj = i;
            g->sym = s;
            continue;
        }
        if (g->defined && !g->common) {
            if (g->bind == BIND_WEAK || os->bind == BIND_WEAK) {
                if (g->bind == BIND_WEAK && os->bind != BIND_WEAK) goto take;
                continue;
            }
            lerror(l, "%s: duplicate symbol '%s' (also in %s)", o->name, os->name, l->objs[g->obj]->name);
            continue;
        }
    take:
        g->defined = true;
        g->common = false;
        g->obj = i;
        g->sym = s;
        g->bind = os->bind;
    }
}

static int classify(ObjSection *s) {
    if (!(s->flags & SEC_ALLOC)) return -1;
    if (s->elf_type == SHT_GROUP || s->elf_type == SHT_NOTE) return -1;
    const char *n = s->name;
    if (!strncmp(n, ".note", 5) || !strncmp(n, ".eh_frame", 9) || !strcmp(n, ".llvm_addrsig")) return -1;
    if (s->flags & SEC_TLS) return s->flags & SEC_NOBITS ? OUT_TBSS : OUT_TDATA;
    if (s->elf_type == SHT_PREINIT_ARRAY || !strncmp(n, ".preinit_array", 14)) return OUT_PREINIT;
    if (s->elf_type == SHT_INIT_ARRAY || !strncmp(n, ".init_array", 11) || !strncmp(n, ".ctors", 6)) return OUT_INIT;
    if (s->elf_type == SHT_FINI_ARRAY || !strncmp(n, ".fini_array", 11) || !strncmp(n, ".dtors", 6)) return OUT_FINI;
    if (s->flags & SEC_TEXT) return OUT_TEXT;
    if (!(s->flags & SEC_WRITE)) return OUT_RODATA;
    if (s->flags & SEC_NOBITS) return OUT_BSS;
    return OUT_DATA;
}

#define MAXU(a, b) ((a) > (b) ? (a) : (b))
static uint64_t align_up(uint64_t x, uint64_t a) { return a > 1 ? (x + a - 1) & ~(a - 1) : x; }

// The address a symbol of object o stands for (0 if undefined weak).
static bool sym_addr(Linker *l, SymTab *t, Object *o, int s, uint64_t *addr) {
    ObjSym *os = &o->syms[s];
    if (os->bind != BIND_LOCAL && os->name[0]) {
        GSym *g = gsym(t, os->name, false);
        if (g && g->defined) {
            *addr = g->addr;
            return true;
        }
        if (os->bind == BIND_WEAK || (g && !g->referenced_strong)) {
            *addr = 0;
            return true;
        }
        lerror(l, "undefined symbol '%s' (referenced from %s)", os->name, o->name);
        return false;
    }
    if (os->sec == SEC_ABS) *addr = os->value;
    else if (os->sec > 0 && os->sec < o->nsecs) *addr = o->secs[os->sec].addr + os->value;
    else *addr = 0;
    return true;
}

bool link_write(Linker *l, const char *out) {
    SymTab t = {0};
    if (!l->base) l->base = 0x400000;
    if (!l->entry) l->entry = "_start";
    for (int i = 0; i < l->nobjs; i++) add_symbols(l, &t, i);
    gsym(&t, l->entry, true)->referenced_strong = true;

    // pull archive members in until nothing more resolves
    for (bool progress = true; progress && !l->error;) {
        progress = false;
        for (int a = 0; a < l->narchives; a++) {
            Archive *ar = l->archives[a];
            for (int k = 0; k < ar->nsyms; k++) {
                int m = ar->symmember[k];
                if (m < 0 || ar->loaded[m]) continue;
                GSym *g = gsym(&t, ar->symnames[k], false);
                if (!g || g->defined || !g->referenced_strong) continue;
                ar->loaded[m] = true;
                char *err = NULL;
                char *name = malloc(strlen(ar->path) + strlen(ar->members[m].name) + 3);
                sprintf(name, "%s(%s)", ar->path, ar->members[m].name);
                Object *o = obj_read_elf(name, ar->members[m].data, ar->members[m].len, &err);
                if (!o) {
                    lerror(l, "%s: %s", name, err);
                    break;
                }
                link_add_object(l, o);
                add_symbols(l, &t, l->nobjs - 1);
                progress = true;
            }
        }
    }
    if (l->error) return false;

    // GOT slots for GOTPCREL relocations
    int ngot = 0;
    for (int i = 0; i < l->nobjs; i++) {
        Object *o = l->objs[i];
        for (int s = 1; s < o->nsecs; s++)
            for (int r = 0; r < o->secs[s].nrels; r++) {
                int ty = o->secs[s].rels[r].type;
                if (ty != R_X86_64_GOTPCREL && ty != R_X86_64_GOTPCRELX && ty != R_X86_64_REX_GOTPCRELX) continue;
                ObjSym *os = &o->syms[o->secs[s].rels[r].sym];
                if (os->bind == BIND_LOCAL) {
                    lerror(l, "%s: GOT reference to a local symbol is not supported", o->name);
                    return false;
                }
                GSym *g = gsym(&t, os->name, true);
                if (!g->got) g->got = ++ngot;
            }
    }

    // place input sections into output sections
    OutSec outs[NOUT];
    memset(outs, 0, sizeof(outs));
    for (int k = 0; k < NOUT; k++) outs[k].align = 1;
    for (int i = 0; i < l->nobjs; i++) {
        Object *o = l->objs[i];
        for (int s = 1; s < o->nsecs; s++) {
            ObjSection *sec = &o->secs[s];
            int k = classify(sec);
            sec->out = k;
            if (k < 0) continue;
            OutSec *os = &outs[k];
            if (sec->align > os->align) os->align = sec->align;
            os->size = align_up(os->size, sec->align);
            sec->out_off = os->size;
            os->size += (sec->flags & SEC_NOBITS) ? sec->size : sec->data.len;
        }
    }
    outs[OUT_GOT].size = ngot * 8;
    outs[OUT_GOT].align = 8;
    // common symbols go to the end of .bss
    for (int i = 0; i < t.n; i++) {
        GSym *g = &t.syms[i];
        if (!g->common) continue;
        uint64_t a = g->common_align ? g->common_align : 8;
        if (a > outs[OUT_BSS].align) outs[OUT_BSS].align = a;
        outs[OUT_BSS].size = align_up(outs[OUT_BSS].size, a);
        g->addr = outs[OUT_BSS].size; // offset for now
        outs[OUT_BSS].size += g->common_size;
    }

    // addresses: headers + text | rodata | tdata tbss init.. data got bss
    int nph = 6; // 3 LOAD, TLS, GNU_STACK, PHDR... (PHDR omitted; kernel finds headers in LOAD 1)
    uint64_t hdr = sizeof(Elf64_Ehdr) + nph * sizeof(Elf64_Phdr);
    uint64_t addr = l->base + hdr;
    outs[OUT_TEXT].addr = align_up(addr, outs[OUT_TEXT].align);
    addr = outs[OUT_TEXT].addr + outs[OUT_TEXT].size;
    addr = align_up(addr, 0x1000);
    outs[OUT_RODATA].addr = align_up(addr, outs[OUT_RODATA].align);
    addr = outs[OUT_RODATA].addr + outs[OUT_RODATA].size;
    addr = align_up(addr, 0x1000);
    uint64_t data_start = addr;
    for (int k = OUT_TDATA; k < NOUT; k++) {
        outs[k].addr = align_up(addr, outs[k].align);
        addr = outs[k].addr + outs[k].size;
    }
    uint64_t end = addr;
    for (int i = 0; i < t.n; i++)
        if (t.syms[i].common) t.syms[i].addr += outs[OUT_BSS].addr;

    for (int i = 0; i < l->nobjs; i++) {
        Object *o = l->objs[i];
        for (int s = 1; s < o->nsecs; s++)
            if (o->secs[s].out >= 0) o->secs[s].addr = outs[o->secs[s].out].addr + o->secs[s].out_off;
    }

    // linker-defined symbols
    struct {
        const char *name;
        uint64_t addr;
    } defs[] = {
        {"__preinit_array_start", outs[OUT_PREINIT].addr},
        {"__preinit_array_end", outs[OUT_PREINIT].addr + outs[OUT_PREINIT].size},
        {"__init_array_start", outs[OUT_INIT].addr},
        {"__init_array_end", outs[OUT_INIT].addr + outs[OUT_INIT].size},
        {"__fini_array_start", outs[OUT_FINI].addr},
        {"__fini_array_end", outs[OUT_FINI].addr + outs[OUT_FINI].size},
        {"__bss_start", outs[OUT_BSS].addr},
        {"_edata", outs[OUT_BSS].addr},
        {"_end", end},
        {"end", end},
        {"_etext", outs[OUT_TEXT].addr + outs[OUT_TEXT].size},
        {"__ehdr_start", l->base},
        {"__executable_start", l->base},
        {"_GLOBAL_OFFSET_TABLE_", outs[OUT_GOT].addr},
    };
    for (size_t k = 0; k < sizeof(defs) / sizeof(defs[0]); k++) {
        GSym *g = gsym(&t, defs[k].name, false);
        if (g && !g->defined) {
            g->defined = true;
            g->addr = defs[k].addr;
        }
    }
    for (int i = 0; i < t.n; i++) {
        GSym *g = &t.syms[i];
        if (!g->defined || g->common || g->obj < 0) continue;
        Object *o = l->objs[g->obj];
        ObjSym *os = &o->syms[g->sym];
        if (os->sec == SEC_ABS) g->addr = os->value;
        else g->addr = o->secs[os->sec].addr + os->value;
    }
    for (int i = 0; i < t.n; i++) {
        GSym *g = &t.syms[i];
        if (!g->defined && g->referenced_strong) {
            lerror(l, "undefined symbol '%s' (referenced from %s)", g->name, g->ref_from ? g->ref_from : "?");
            return false;
        }
    }

    // output section contents
    for (int i = 0; i < l->nobjs; i++) {
        Object *o = l->objs[i];
        for (int s = 1; s < o->nsecs; s++) {
            ObjSection *sec = &o->secs[s];
            if (sec->out < 0 || (sec->flags & SEC_NOBITS)) continue;
            OutSec *os = &outs[sec->out];
            if (os->data.len < sec->out_off) buf_zero(&os->data, sec->out_off - os->data.len);
            buf_add(&os->data, sec->data.data, sec->data.len);
        }
    }
    for (int k = 0; k < NOUT; k++)
        if (k != OUT_TBSS && k != OUT_BSS && outs[k].data.len < outs[k].size)
            buf_zero(&outs[k].data, outs[k].size - outs[k].data.len);
    for (int i = 0; i < t.n; i++)
        if (t.syms[i].got) memcpy(outs[OUT_GOT].data.data + (t.syms[i].got - 1) * 8, &t.syms[i].addr, 8);

    // TLS: offsets from the thread pointer, which points just past the block
    uint64_t tls_start = outs[OUT_TDATA].addr;
    uint64_t tls_align = MAXU(outs[OUT_TDATA].align, outs[OUT_TBSS].align);
    uint64_t tls_memsz = outs[OUT_TBSS].addr + outs[OUT_TBSS].size - tls_start;
    if (!outs[OUT_TBSS].size) tls_memsz = outs[OUT_TDATA].size;
    uint64_t tls_end = tls_start + align_up(tls_memsz, tls_align);

    // relocations
    for (int i = 0; i < l->nobjs && !l->error; i++) {
        Object *o = l->objs[i];
        for (int s = 1; s < o->nsecs; s++) {
            ObjSection *sec = &o->secs[s];
            if (sec->out < 0) continue;
            if (sec->flags & SEC_NOBITS) continue;
            OutSec *os = &outs[sec->out];
            for (int r = 0; r < sec->nrels; r++) {
                ObjReloc *rel = &sec->rels[r];
                uint64_t S;
                if (!sym_addr(l, &t, o, rel->sym, &S)) return false;
                uint64_t P = sec->addr + rel->offset;
                int64_t A = rel->addend;
                uint8_t *loc = os->data.data + sec->out_off + rel->offset;
                if (rel->offset + 4 > sec->data.len) {
                    lerror(l, "%s: relocation outside its section", o->name);
                    return false;
                }
                int64_t v;
                switch (rel->type) {
                case R_X86_64_NONE:
                    break;
                case R_X86_64_64:
                    v = S + A;
                    memcpy(loc, &v, 8);
                    break;
                case R_X86_64_PC64:
                    v = S + A - P;
                    memcpy(loc, &v, 8);
                    break;
                case R_X86_64_PC32:
                case R_X86_64_PLT32:
                    v = S + A - P;
                    if (v != (int32_t)v) goto overflow;
                    memcpy(loc, &v, 4);
                    break;
                case R_X86_64_32:
                    v = S + A;
                    if ((uint64_t)v != (uint32_t)v) goto overflow;
                    memcpy(loc, &v, 4);
                    break;
                case R_X86_64_32S:
                    v = S + A;
                    if (v != (int32_t)v) goto overflow;
                    memcpy(loc, &v, 4);
                    break;
                case R_X86_64_TPOFF32:
                    v = S + A - tls_end;
                    memcpy(loc, &v, 4);
                    break;
                case R_X86_64_GOTPCREL:
                case R_X86_64_GOTPCRELX:
                case R_X86_64_REX_GOTPCRELX: {
                    GSym *g = gsym(&t, o->syms[rel->sym].name, false);
                    v = outs[OUT_GOT].addr + (g->got - 1) * 8 + A - P;
                    memcpy(loc, &v, 4);
                    break;
                }
                default:
                    lerror(l, "%s: unsupported relocation type %d", o->name, rel->type);
                    return false;
                }
                continue;
            overflow:
                lerror(l, "%s: relocation to '%s' out of range", o->name, o->syms[rel->sym].name);
                return false;
            }
        }
    }
    if (l->error) return false;

    GSym *entry = gsym(&t, l->entry, false);
    if (!entry || !entry->defined) {
        lerror(l, "no entry point '%s'", l->entry);
        return false;
    }

    // the file: segments start at file offsets congruent to their addresses
    Buf f = {0};
    buf_zero(&f, hdr);
    uint64_t text_off = outs[OUT_TEXT].addr - l->base;
    buf_zero(&f, text_off - f.len);
    buf_add(&f, outs[OUT_TEXT].data.data, outs[OUT_TEXT].data.len);
    uint64_t seg1_size = f.len;
    buf_zero(&f, align_up(f.len, 0x1000) - f.len);
    uint64_t ro_off = f.len + (outs[OUT_RODATA].addr & 0xfff);
    buf_zero(&f, ro_off - f.len);
    buf_add(&f, outs[OUT_RODATA].data.data, outs[OUT_RODATA].data.len);
    uint64_t seg2_off = ro_off - (outs[OUT_RODATA].addr & 0xfff), seg2_end = f.len;
    buf_zero(&f, align_up(f.len, 0x1000) - f.len);
    uint64_t seg3_off = f.len;
    for (int k = OUT_TDATA; k < OUT_BSS; k++) {
        if (k == OUT_TBSS) continue;
        uint64_t want = seg3_off + (outs[k].addr - data_start);
        if (f.len < want) buf_zero(&f, want - f.len);
        buf_add(&f, outs[k].data.data, outs[k].data.len);
    }
    uint64_t seg3_file = f.len - seg3_off;

    Elf64_Ehdr *eh = (Elf64_Ehdr *)f.data;
    memcpy(eh->e_ident, ELFMAG, 4);
    eh->e_ident[EI_CLASS] = ELFCLASS64;
    eh->e_ident[EI_DATA] = ELFDATA2LSB;
    eh->e_ident[EI_VERSION] = EV_CURRENT;
    eh->e_type = ET_EXEC;
    eh->e_machine = EM_X86_64;
    eh->e_version = EV_CURRENT;
    eh->e_entry = entry->addr;
    eh->e_phoff = sizeof(Elf64_Ehdr);
    eh->e_ehsize = sizeof(Elf64_Ehdr);
    eh->e_phentsize = sizeof(Elf64_Phdr);
    eh->e_phnum = nph;
    Elf64_Phdr *ph = (Elf64_Phdr *)(f.data + sizeof(Elf64_Ehdr));
    ph[0] = (Elf64_Phdr){PT_LOAD, PF_R | PF_X, 0, l->base, l->base, seg1_size, seg1_size, 0x1000};
    uint64_t ro_base = outs[OUT_RODATA].addr & ~0xfffULL;
    ph[1] = (Elf64_Phdr){PT_LOAD, PF_R, seg2_off, ro_base, ro_base, seg2_end - seg2_off, seg2_end - seg2_off, 0x1000};
    ph[2] = (Elf64_Phdr){PT_LOAD, PF_R | PF_W, seg3_off, data_start, data_start, seg3_file, end - data_start, 0x1000};
    ph[3] = (Elf64_Phdr){PT_TLS, PF_R, seg3_off + (tls_start - data_start), tls_start, tls_start,
                         outs[OUT_TDATA].size, tls_memsz, tls_align};
    if (!tls_memsz) ph[3].p_type = PT_NULL;
    ph[4] = (Elf64_Phdr){PT_GNU_STACK, PF_R | PF_W, 0, 0, 0, 0, 0, 16};
    ph[5] = (Elf64_Phdr){PT_NULL};

    FILE *fp = fopen(out, "wb");
    if (!fp) {
        lerror(l, "cannot write %s", out);
        return false;
    }
    bool ok = fwrite(f.data, 1, f.len, fp) == f.len;
    if (fclose(fp)) ok = false;
    if (!ok) {
        lerror(l, "cannot write %s", out);
        return false;
    }
    chmod(out, 0755);
    return true;
}
