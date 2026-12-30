// Objects in memory, and reading and writing them as ELF64 relocatable files
// and GNU/BSD-style `ar` archives (the kind llvm-ar and GNU ar write).
#include "obj.h"
#include "elf64.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef SHT_INIT_ARRAY
#define SHT_INIT_ARRAY 14
#define SHT_FINI_ARRAY 15
#define SHT_PREINIT_ARRAY 16
#endif
#ifndef SHF_TLS
#define SHF_TLS 0x400
#endif
#ifndef STT_TLS
#define STT_TLS 6
#endif

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n);
    if (!p && n) {
        fprintf(stderr, "out of memory\n");
        exit(1);
    }
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = xrealloc(NULL, n + 1);
    memcpy(p, s, n + 1);
    return p;
}

void buf_grow(Buf *b, size_t n) {
    if (b->len + n <= b->cap) return;
    size_t cap = b->cap ? b->cap * 2 : 256;
    while (cap < b->len + n) cap *= 2;
    b->data = xrealloc(b->data, cap);
    b->cap = cap;
}
void buf_add(Buf *b, const void *p, size_t n) {
    buf_grow(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}
void buf_byte(Buf *b, uint8_t v) { buf_add(b, &v, 1); }
void buf_u16(Buf *b, uint16_t v) { buf_add(b, &v, 2); }
void buf_u32(Buf *b, uint32_t v) { buf_add(b, &v, 4); }
void buf_u64(Buf *b, uint64_t v) { buf_add(b, &v, 8); }
void buf_zero(Buf *b, size_t n) {
    buf_grow(b, n);
    memset(b->data + b->len, 0, n);
    b->len += n;
}
void buf_align(Buf *b, size_t align) {
    if (align > 1 && b->len % align) buf_zero(b, align - b->len % align);
}

Object *obj_new(const char *name) {
    Object *o = calloc(1, sizeof(*o));
    o->name = xstrdup(name);
    o->nsecs = o->nsyms = 1;
    o->capsecs = o->capsyms = 16;
    o->secs = calloc(o->capsecs, sizeof(ObjSection));
    o->syms = calloc(o->capsyms, sizeof(ObjSym));
    o->secs[0].name = "";
    o->syms[0].name = "";
    return o;
}

int obj_find_section(Object *o, const char *name) {
    for (int i = 1; i < o->nsecs; i++)
        if (!strcmp(o->secs[i].name, name)) return i;
    return 0;
}

static int elf_type_for(const char *name, int flags) {
    if (flags & SEC_NOBITS) return SHT_NOBITS;
    if (!strncmp(name, ".init_array", 11)) return SHT_INIT_ARRAY;
    if (!strncmp(name, ".fini_array", 11)) return SHT_FINI_ARRAY;
    if (!strncmp(name, ".preinit_array", 14)) return SHT_PREINIT_ARRAY;
    return SHT_PROGBITS;
}

int obj_section(Object *o, const char *name, int flags, uint64_t align) {
    int i = obj_find_section(o, name);
    if (i) {
        if (align > o->secs[i].align) o->secs[i].align = align;
        return i;
    }
    if (o->nsecs == o->capsecs) {
        o->capsecs *= 2;
        o->secs = xrealloc(o->secs, o->capsecs * sizeof(ObjSection));
    }
    ObjSection *s = &o->secs[o->nsecs];
    memset(s, 0, sizeof(*s));
    s->name = xstrdup(name);
    s->flags = flags | SEC_ALLOC;
    s->align = align ? align : 1;
    s->elf_type = elf_type_for(name, flags);
    return o->nsecs++;
}

int obj_find_symbol(Object *o, const char *name) {
    for (int i = o->nsyms - 1; i > 0; i--)
        if (o->syms[i].bind != BIND_LOCAL && !strcmp(o->syms[i].name, name)) return i;
    return 0;
}

int obj_symbol(Object *o, const char *name, int bind, int type, int sec, uint64_t value, uint64_t size) {
    if (bind != BIND_LOCAL) {
        int i = obj_find_symbol(o, name);
        if (i) { // a reference made before the definition
            ObjSym *s = &o->syms[i];
            s->bind = bind;
            s->type = type;
            s->sec = sec;
            s->value = value;
            s->size = size;
            return i;
        }
    }
    if (o->nsyms == o->capsyms) {
        o->capsyms *= 2;
        o->syms = xrealloc(o->syms, o->capsyms * sizeof(ObjSym));
    }
    o->syms[o->nsyms] = (ObjSym){xstrdup(name), bind, type, sec, value, size, false};
    return o->nsyms++;
}

int obj_ref_symbol(Object *o, const char *name) {
    int i = obj_find_symbol(o, name);
    return i ? i : obj_symbol(o, name, BIND_GLOBAL, SYM_NOTYPE, SEC_UNDEF, 0, 0);
}

void obj_reloc(Object *o, int sec, uint64_t offset, int type, int sym, int64_t addend) {
    ObjSection *s = &o->secs[sec];
    if (s->nrels == s->caprels) {
        s->caprels = s->caprels ? s->caprels * 2 : 32;
        s->rels = xrealloc(s->rels, s->caprels * sizeof(ObjReloc));
    }
    s->rels[s->nrels++] = (ObjReloc){offset, type, sym, addend};
}

bool is_elf_object(const uint8_t *d, size_t len) {
    return len >= sizeof(Elf64_Ehdr) && !memcmp(d, ELFMAG, 4) && d[EI_CLASS] == ELFCLASS64 &&
           ((const Elf64_Ehdr *)d)->e_type == ET_REL;
}

bool is_archive(const uint8_t *d, size_t len) { return len >= 8 && !memcmp(d, "!<arch>\n", 8); }

#define BAD(msg)          \
    do {                  \
        *err = (msg);     \
        return NULL;      \
    } while (0)

Object *obj_read_elf(const char *name, const uint8_t *d, size_t len, char **err) {
    if (!is_elf_object(d, len)) BAD("not an ELF relocatable file");
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)d;
    if (eh->e_machine != EM_X86_64) BAD("not an x86-64 object");
    if (eh->e_shoff + (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr) > len) BAD("truncated");
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(d + eh->e_shoff);
    int n = eh->e_shnum;
    if (eh->e_shstrndx >= n) BAD("bad section names");
    const char *shstr = (const char *)d + sh[eh->e_shstrndx].sh_offset;

    Object *o = obj_new(name);
    o->capsecs = n + 1;
    o->secs = xrealloc(o->secs, o->capsecs * sizeof(ObjSection));
    memset(o->secs, 0, o->capsecs * sizeof(ObjSection));
    o->secs[0].name = "";
    o->nsecs = n;
    int symtab = 0;
    for (int i = 1; i < n; i++) {
        ObjSection *s = &o->secs[i];
        s->name = xstrdup(shstr + sh[i].sh_name);
        s->elf_type = sh[i].sh_type;
        s->align = sh[i].sh_addralign ? sh[i].sh_addralign : 1;
        s->size = sh[i].sh_size;
        if (sh[i].sh_flags & SHF_ALLOC) s->flags |= SEC_ALLOC;
        if (sh[i].sh_flags & SHF_WRITE) s->flags |= SEC_WRITE;
        if (sh[i].sh_flags & SHF_EXECINSTR) s->flags |= SEC_TEXT;
        if (sh[i].sh_flags & SHF_TLS) s->flags |= SEC_TLS;
        if (sh[i].sh_type == SHT_NOBITS) s->flags |= SEC_NOBITS;
        else if (sh[i].sh_type != SHT_NULL) {
            if (sh[i].sh_offset + sh[i].sh_size > len) BAD("truncated section");
            if (s->flags & SEC_ALLOC) buf_add(&s->data, d + sh[i].sh_offset, sh[i].sh_size);
        }
        if (sh[i].sh_type == SHT_SYMTAB) symtab = i;
        if (sh[i].sh_flags & 0x800 /* SHF_COMPRESSED */) s->flags &= ~SEC_ALLOC;
    }
    if (symtab) {
        const Elf64_Sym *es = (const Elf64_Sym *)(d + sh[symtab].sh_offset);
        int ns = sh[symtab].sh_size / sizeof(Elf64_Sym);
        const char *strs = (const char *)d + sh[sh[symtab].sh_link].sh_offset;
        o->capsyms = ns + 1;
        o->syms = xrealloc(o->syms, o->capsyms * sizeof(ObjSym));
        o->nsyms = ns;
        o->syms[0] = (ObjSym){""};
        for (int i = 1; i < ns; i++) {
            ObjSym *s = &o->syms[i];
            int b = ELF64_ST_BIND(es[i].st_info), t = ELF64_ST_TYPE(es[i].st_info);
            s->name = xstrdup(strs + es[i].st_name);
            s->bind = b == STB_GLOBAL ? BIND_GLOBAL : b == STB_WEAK ? BIND_WEAK : BIND_LOCAL;
            s->type = t;
            s->value = es[i].st_value;
            s->size = es[i].st_size;
            s->hidden = ELF64_ST_VISIBILITY(es[i].st_other) == STV_HIDDEN;
            if (es[i].st_shndx == SHN_UNDEF) s->sec = SEC_UNDEF;
            else if (es[i].st_shndx == SHN_ABS) s->sec = SEC_ABS;
            else if (es[i].st_shndx == SHN_COMMON) s->sec = SEC_COMMON, s->value = es[i].st_value;
            else if (es[i].st_shndx < n) s->sec = es[i].st_shndx;
            else BAD("unsupported section index");
            if (t == STT_SECTION) s->name = xstrdup(o->secs[s->sec].name);
        }
    }
    for (int i = 1; i < n; i++) {
        if (sh[i].sh_type == SHT_REL) BAD("REL relocations are not supported");
        if (sh[i].sh_type != SHT_RELA) continue;
        int target = sh[i].sh_info;
        if (target <= 0 || target >= n) continue;
        const Elf64_Rela *r = (const Elf64_Rela *)(d + sh[i].sh_offset);
        int nr = sh[i].sh_size / sizeof(Elf64_Rela);
        for (int j = 0; j < nr; j++)
            obj_reloc(o, target, r[j].r_offset, ELF64_R_TYPE(r[j].r_info), ELF64_R_SYM(r[j].r_info), r[j].r_addend);
    }
    return o;
}

// --- writing ---

static int strtab_add(Buf *b, const char *s) {
    int off = b->len;
    buf_add(b, s, strlen(s) + 1);
    return off;
}

bool obj_write_elf(Object *o, const char *path) {
    // symbols: locals first, as ELF wants; map[i] is the new index of syms[i]
    int *map = calloc(o->nsyms, sizeof(int));
    Buf syms = {0}, strs = {0}, shstr = {0}, out = {0};
    buf_byte(&strs, 0);
    buf_byte(&shstr, 0);
    Elf64_Sym null = {0};
    buf_add(&syms, &null, sizeof(null));
    int nlocal = 1, k = 1;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 1; i < o->nsyms; i++) {
            ObjSym *s = &o->syms[i];
            if ((s->bind == BIND_LOCAL) != (pass == 0)) continue;
            Elf64_Sym e = {0};
            e.st_name = s->type == SYM_SECTION ? 0 : strtab_add(&strs, s->name);
            int b = s->bind == BIND_LOCAL ? STB_LOCAL : s->bind == BIND_WEAK ? STB_WEAK : STB_GLOBAL;
            e.st_info = ELF64_ST_INFO(b, s->type);
            e.st_other = s->hidden ? STV_HIDDEN : 0;
            e.st_shndx = s->sec == SEC_ABS ? SHN_ABS : s->sec == SEC_COMMON ? SHN_COMMON : s->sec;
            e.st_value = s->value;
            e.st_size = s->size;
            buf_add(&syms, &e, sizeof(e));
            map[i] = k++;
            if (pass == 0) nlocal = k;
        }

    // layout: header, section contents, relocation sections, tables, section headers
    int nsec = o->nsecs; // content sections keep their indices
    int nrela = 0;
    for (int i = 1; i < o->nsecs; i++) nrela += o->secs[i].nrels > 0;
    int total = nsec + nrela + 3; // + .symtab .strtab .shstrtab
    Elf64_Shdr *sh = calloc(total, sizeof(Elf64_Shdr));
    buf_zero(&out, sizeof(Elf64_Ehdr));
    for (int i = 1; i < o->nsecs; i++) {
        ObjSection *s = &o->secs[i];
        sh[i].sh_name = strtab_add(&shstr, s->name);
        sh[i].sh_type = s->elf_type ? s->elf_type : SHT_PROGBITS;
        sh[i].sh_flags = (s->flags & SEC_ALLOC ? SHF_ALLOC : 0) | (s->flags & SEC_WRITE ? SHF_WRITE : 0) |
                         (s->flags & SEC_TEXT ? SHF_EXECINSTR : 0) | (s->flags & SEC_TLS ? SHF_TLS : 0);
        sh[i].sh_addralign = s->align;
        if (s->flags & SEC_NOBITS) {
            sh[i].sh_type = SHT_NOBITS;
            sh[i].sh_offset = out.len;
            sh[i].sh_size = s->size;
        } else {
            buf_align(&out, s->align > 16 ? 16 : s->align);
            sh[i].sh_offset = out.len;
            buf_add(&out, s->data.data, s->data.len);
            sh[i].sh_size = s->data.len;
        }
    }
    int symtab = nsec + nrela, strtab = symtab + 1, shstrtab = symtab + 2;
    int r = nsec;
    for (int i = 1; i < o->nsecs; i++) {
        ObjSection *s = &o->secs[i];
        if (!s->nrels) continue;
        char *name = malloc(strlen(s->name) + 6);
        strcpy(name, ".rela");
        strcat(name, s->name);
        buf_align(&out, 8);
        sh[r].sh_name = strtab_add(&shstr, name);
        sh[r].sh_type = SHT_RELA;
        sh[r].sh_flags = 0x40; // SHF_INFO_LINK
        sh[r].sh_offset = out.len;
        sh[r].sh_link = symtab;
        sh[r].sh_info = i;
        sh[r].sh_addralign = 8;
        sh[r].sh_entsize = sizeof(Elf64_Rela);
        for (int j = 0; j < s->nrels; j++) {
            Elf64_Rela e = {s->rels[j].offset, ELF64_R_INFO((uint64_t)map[s->rels[j].sym], s->rels[j].type),
                            s->rels[j].addend};
            buf_add(&out, &e, sizeof(e));
        }
        sh[r].sh_size = out.len - sh[r].sh_offset;
        r++;
    }
    buf_align(&out, 8);
    sh[symtab] = (Elf64_Shdr){strtab_add(&shstr, ".symtab"), SHT_SYMTAB, 0, 0, out.len, syms.len, strtab, nlocal, 8,
                              sizeof(Elf64_Sym)};
    buf_add(&out, syms.data, syms.len);
    sh[strtab] = (Elf64_Shdr){strtab_add(&shstr, ".strtab"), SHT_STRTAB, 0, 0, out.len, strs.len, 0, 0, 1, 0};
    buf_add(&out, strs.data, strs.len);
    int shname = strtab_add(&shstr, ".shstrtab");
    sh[shstrtab] = (Elf64_Shdr){shname, SHT_STRTAB, 0, 0, out.len, shstr.len, 0, 0, 1, 0};
    buf_add(&out, shstr.data, shstr.len);
    buf_align(&out, 8);
    uint64_t shoff = out.len;
    buf_add(&out, sh, total * sizeof(Elf64_Shdr));

    Elf64_Ehdr *eh = (Elf64_Ehdr *)out.data;
    memcpy(eh->e_ident, ELFMAG, 4);
    eh->e_ident[EI_CLASS] = ELFCLASS64;
    eh->e_ident[EI_DATA] = ELFDATA2LSB;
    eh->e_ident[EI_VERSION] = EV_CURRENT;
    eh->e_type = ET_REL;
    eh->e_machine = EM_X86_64;
    eh->e_version = EV_CURRENT;
    eh->e_shoff = shoff;
    eh->e_ehsize = sizeof(Elf64_Ehdr);
    eh->e_shentsize = sizeof(Elf64_Shdr);
    eh->e_shnum = total;
    eh->e_shstrndx = shstrtab;

    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(out.data, 1, out.len, f) == out.len;
    if (f && fclose(f)) ok = false;
    free(out.data);
    free(syms.data);
    free(strs.data);
    free(shstr.data);
    free(sh);
    free(map);
    return ok;
}

// --- archives ---

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

Archive *archive_read(const char *path, uint8_t *d, size_t len, char **err) {
    if (!is_archive(d, len)) BAD("not an archive");
    Archive *a = calloc(1, sizeof(*a));
    a->path = xstrdup(path);
    a->data = d;
    a->len = len;
    const char *longnames = NULL;
    size_t longlen = 0;
    const uint8_t *symtab = NULL;
    size_t symlen = 0;
    bool sym64 = false;
    uint64_t *offsets = NULL; // member header offsets, parallel to members
    int cap = 0;
    size_t pos = 8;
    while (pos + 60 <= len) {
        const char *h = (const char *)d + pos;
        size_t size = strtoul(h + 48, NULL, 10);
        size_t body = pos + 60;
        if (body + size > len) BAD("truncated archive");
        char name[17];
        memcpy(name, h, 16);
        name[16] = 0;
        if (!strncmp(name, "/               ", 16)) symtab = d + body, symlen = size;
        else if (!strncmp(name, "/SYM64/", 7)) symtab = d + body, symlen = size, sym64 = true;
        else if (!strncmp(name, "//", 2)) longnames = (const char *)d + body, longlen = size;
        else if (!strncmp(name, "__.SYMDEF", 9)) {
        } else {
            char *mname;
            if (name[0] == '/' && longnames) {
                size_t off = strtoul(name + 1, NULL, 10);
                size_t e = off;
                while (e < longlen && longnames[e] != '/' && longnames[e] != '\n') e++;
                mname = malloc(e - off + 1);
                memcpy(mname, longnames + off, e - off);
                mname[e - off] = 0;
            } else {
                int e = 0;
                while (e < 16 && name[e] != '/' && name[e] != ' ') e++;
                name[e] = 0;
                mname = xstrdup(name);
            }
            if (a->nmembers == cap) {
                cap = cap ? cap * 2 : 32;
                a->members = xrealloc(a->members, cap * sizeof(ArchiveMember));
                offsets = xrealloc(offsets, cap * sizeof(uint64_t));
            }
            offsets[a->nmembers] = pos;
            a->members[a->nmembers++] = (ArchiveMember){mname, d + body, size};
        }
        pos = body + size + (size & 1);
    }
    a->loaded = calloc(a->nmembers + 1, 1);
    if (symtab) {
        int w = sym64 ? 8 : 4;
        uint64_t n = sym64 ? be64(symtab) : be32(symtab);
        if ((n + 1) * w > symlen) BAD("bad archive symbol table");
        const char *names = (const char *)symtab + (n + 1) * w;
        const char *end = (const char *)symtab + symlen;
        a->symnames = malloc(n * sizeof(char *));
        a->symmember = malloc(n * sizeof(int));
        for (uint64_t i = 0; i < n && names < end; i++) {
            uint64_t off = sym64 ? be64(symtab + w + i * w) : be32(symtab + w + i * w);
            int m = -1;
            for (int j = 0; j < a->nmembers; j++)
                if (offsets[j] == off) {
                    m = j;
                    break;
                }
            a->symnames[a->nsyms] = (char *)names;
            a->symmember[a->nsyms] = m;
            a->nsyms++;
            names += strnlen(names, end - names) + 1;
        }
    } else {
        // no index: read every member's symbol table instead
        for (int j = 0; j < a->nmembers; j++) {
            char *e;
            Object *o = obj_read_elf(a->members[j].name, a->members[j].data, a->members[j].len, &e);
            if (!o) continue;
            for (int i = 1; i < o->nsyms; i++)
                if (o->syms[i].bind != BIND_LOCAL && o->syms[i].sec != SEC_UNDEF) {
                    a->symnames = xrealloc(a->symnames, (a->nsyms + 1) * sizeof(char *));
                    a->symmember = xrealloc(a->symmember, (a->nsyms + 1) * sizeof(int));
                    a->symnames[a->nsyms] = o->syms[i].name;
                    a->symmember[a->nsyms++] = j;
                }
        }
    }
    free(offsets);
    return a;
}

uint8_t *read_whole_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char tmp[65536];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) buf_add(&b, tmp, n);
    fclose(f);
    buf_byte(&b, 0); // a terminator for text readers
    *len = b.len - 1;
    return b.data;
}
