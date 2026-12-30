// ELF64 structures shared by the loader and (later) the kernel's program loader.
#pragma once
#include <stdint.h>

#define ELF_MAGIC 0x464C457FU // "\x7FELF" little endian
#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define ET_EXEC 2
#define ET_DYN 3
#define EM_X86_64 62
#define EM_AARCH64 183
#if defined(__aarch64__)
#define EM_NATIVE EM_AARCH64
#else
#define EM_NATIVE EM_X86_64
#endif
#define PT_LOAD 1
#define PT_INTERP 3
#define PT_PHDR 6

#define PF_X 1
#define PF_W 2
#define PF_R 4

typedef struct {
    uint32_t e_magic;
    uint8_t e_class, e_data, e_version, e_osabi;
    uint8_t e_pad[8];
    uint16_t e_type, e_machine;
    uint32_t e_version2;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf64_Phdr;
