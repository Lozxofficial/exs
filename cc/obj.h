// Object files in memory: sections, symbols and relocations, as compilers
// produce them and the linker consumes them. ELF64 relocatable files (.o) and
// archives (.a) are read into this form and written from it (obj.c), and
// link.c links a set of them into a static executable. Nothing here knows
// about any source language; relocation types are ELF's for the target
// machine (x86-64 today).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *data;
    size_t len, cap;
} Buf;

void buf_grow(Buf *b, size_t n);
void buf_add(Buf *b, const void *p, size_t n);
void buf_byte(Buf *b, uint8_t v);
void buf_u16(Buf *b, uint16_t v);
void buf_u32(Buf *b, uint32_t v);
void buf_u64(Buf *b, uint64_t v);
void buf_zero(Buf *b, size_t n);
void buf_align(Buf *b, size_t align);

// relocation types (x86-64 ELF numbering)
enum {
    R_X86_64_NONE = 0,
    R_X86_64_64 = 1,
    R_X86_64_PC32 = 2,
    R_X86_64_PLT32 = 4,
    R_X86_64_GOTPCREL = 9,
    R_X86_64_32 = 10,
    R_X86_64_32S = 11,
    R_X86_64_PC64 = 24,
    R_X86_64_TPOFF32 = 23,
    R_X86_64_GOTPCRELX = 41,
    R_X86_64_REX_GOTPCRELX = 42,
};

typedef struct {
    uint64_t offset;
    int type;
    int sym;        // index into Object.syms
    int64_t addend;
} ObjReloc;

enum { SEC_TEXT = 1, SEC_WRITE = 2, SEC_ALLOC = 4, SEC_NOBITS = 8, SEC_TLS = 16 };

typedef struct {
    char *name;
    int flags;
    uint64_t align;
    Buf data;          // contents (empty for NOBITS)
    uint64_t size;     // size, also for NOBITS
    ObjReloc *rels;
    int nrels, caprels;
    int elf_type;      // SHT_PROGBITS, SHT_INIT_ARRAY, ...
    // linking
    bool live;
    uint64_t addr;
    uint64_t out_off;  // offset within its output section
    int out;           // output section index
} ObjSection;

enum { SYM_NOTYPE, SYM_OBJECT, SYM_FUNC, SYM_SECTION, SYM_FILE, SYM_TLS = 6 };
enum { BIND_LOCAL, BIND_GLOBAL, BIND_WEAK };
#define SEC_UNDEF 0
#define SEC_ABS -1
#define SEC_COMMON -2

typedef struct {
    char *name;
    int bind;
    int type;
    int sec;           // index into Object.secs (1-based like ELF; 0 undefined)
    uint64_t value;
    uint64_t size;
    bool hidden;
} ObjSym;

typedef struct Object {
    char *name;        // for messages: file or archive(member)
    ObjSection *secs;  // secs[0] is unused, like ELF's null section
    int nsecs, capsecs;
    ObjSym *syms;      // syms[0] is unused
    int nsyms, capsyms;
} Object;

Object *obj_new(const char *name);
int obj_section(Object *o, const char *name, int flags, uint64_t align);
int obj_find_section(Object *o, const char *name);
int obj_symbol(Object *o, const char *name, int bind, int type, int sec, uint64_t value, uint64_t size);
int obj_find_symbol(Object *o, const char *name);
// a symbol for `name`, created undefined if it is not there yet
int obj_ref_symbol(Object *o, const char *name);
void obj_reloc(Object *o, int sec, uint64_t offset, int type, int sym, int64_t addend);

// ELF relocatable files and archives
Object *obj_read_elf(const char *name, const uint8_t *data, size_t len, char **err);
bool obj_write_elf(Object *o, const char *path);
bool is_elf_object(const uint8_t *data, size_t len);
bool is_archive(const uint8_t *data, size_t len);

typedef struct {
    char *name;
    const uint8_t *data;
    size_t len;
} ArchiveMember;

typedef struct {
    char *path;
    uint8_t *data;
    size_t len;
    ArchiveMember *members;
    int nmembers;
    // symbol index: symbol name -> member
    char **symnames;
    int *symmember;
    int nsyms;
    bool *loaded;
} Archive;

Archive *archive_read(const char *path, uint8_t *data, size_t len, char **err);

// The linker (link.c).
typedef struct {
    Object **objs;
    int nobjs, capobjs;
    Archive **archives;
    int narchives, caparchives;
    uint64_t base;      // image base (0x400000)
    const char *entry;  // entry symbol (_start)
    char *error;        // the first error, when link fails
} Linker;

void link_add_object(Linker *l, Object *o);
void link_add_archive(Linker *l, Archive *a);
// links everything into a static ELF executable at `out`; false on errors
bool link_write(Linker *l, const char *out);
uint8_t *read_whole_file(const char *path, size_t *len);
