// as: the exs assembler, as a library.
//
// It reads GNU-style x86-64 assembly (AT&T syntax, or Intel syntax after
// .intel_syntax) and makes a standard ELF64 relocatable object (.o), the same
// kind clang and GNU as make, so its objects link with theirs. Compilers on
// exs (cc, c++, rustc) hand it the assembly text they write and read the
// object back; the `as` command (main.c) is the same code behind a command
// line.
//
// The x86-64 parts (operands and the instruction encoder) live in x86.c,
// behind the small interface in as_int.h, so another architecture can sit
// beside it later.
#ifndef EXS_AS_H
#define EXS_AS_H

#include <stddef.h>

// Assembles `text` (NUL-terminated). `name` is the file name used in error
// messages ("name:line: error: ..."). On success returns 0 and sets *elf_out
// to a malloc'd ELF64 relocatable object of *len_out bytes. On failure returns
// -1 and writes the error messages, one per line, into err (if errlen > 0).
int as_assemble(const char *text, const char *name, unsigned char **elf_out, size_t *len_out, char *err,
                size_t errlen);

// The same, but links the result on its own into a static executable (ET_EXEC
// at 0x400000) that starts at `entry` (NULL: "_start"). Only for programs
// that need nothing from other files, such as ones that call the kernel with
// `syscall` directly: anything left undefined is an error.
int as_assemble_exe(const char *text, const char *name, const char *entry, unsigned char **elf_out,
                    size_t *len_out, char *err, size_t errlen);

#endif
