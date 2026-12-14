// exwin: runs Windows x64 console programs (PE32+ .exe files) on exs.
//
// Like Wine, exwin is a loader plus its own versions of the Windows DLLs: it
// maps the .exe (and any DLLs that come with it) into memory, fixes up their
// relocations, points their imports at the functions in this directory
// (kernel32.c, msvcrt.c...), builds a TEB/PEB and starts the program. Windows
// code calls those functions with the Microsoft x64 calling convention, so
// each one is declared WINAPI (clang's ms_abi); inside, they are plain C on
// exs's own C library and system calls.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define WINAPI __attribute__((ms_abi))

typedef uint16_t wchar16; // Windows' wchar_t: UTF-16
typedef int32_t BOOL;
typedef uint32_t DWORD;
typedef void *HANDLE;

// --- modules: the program, its DLLs and the built-in DLLs ---

struct export {
    const char *name;
    void *addr;
};

struct module {
    struct module *next;
    char name[64];        // lower case, "kernel32.dll"
    char path[256];       // for a loaded PE file
    uint8_t *base;        // image base (for a built-in DLL: the module itself)
    uint64_t size;
    const struct export *exports; // built-in DLLs
    int tls_index;        // -1: no TLS
    void *tls_template;
    uint64_t tls_size, tls_zero;
    uint64_t tls_callbacks;
    uint32_t entry;       // RVA of the entry point (DllMain for a DLL)
    int is_dll;
    int attached;
};

extern struct module *modules;
extern struct module *main_module;
extern int verbose;

struct module *find_module(const char *name);
struct module *module_from_handle(void *h);
struct module *load_library(const char *name); // built-in or a .dll file
void *module_export(struct module *m, const char *name, int ordinal);
void *lookup_builtin(const char *dll, const char *name);
void *unimplemented_stub(const char *dll, const char *name);
void attach_modules(void);

extern const struct export kernel32_exports[], msvcrt_exports[], ntdll_exports[], user32_exports[],
    advapi32_exports[], ucrt_exports[];

// --- the TEB, per thread ---

#define TLS_SLOTS 64
#define TLS_MODULES 32

struct teb {
    // NT_TIB
    void *exception_list;
    void *stack_base;
    void *stack_limit;
    void *subsystem_tib;
    void *fiber_data;
    void *arbitrary;
    struct teb *self;          // 0x30
    void *env;                 // 0x38
    uint64_t pid, tid;         // 0x40 client id
    void *rpc;                 // 0x50
    void **tls_pointer;        // 0x58 ThreadLocalStoragePointer
    void *peb;                 // 0x60
    uint32_t last_error;       // 0x68
    uint8_t pad[0x1480 - 0x6C];
    void *tls_slots[TLS_SLOTS]; // 0x1480 TlsSlots
    // ours
    void *module_tls[TLS_MODULES];
};

struct peb {
    uint8_t inherited, read_image_options, being_debugged, bits;
    uint32_t pad;
    void *mutant;
    void *image_base;     // 0x10
    void *ldr;            // 0x18
    void *params;         // 0x20
    void *subsystem_data; // 0x28
    void *process_heap;   // 0x30
};

extern struct peb the_peb;
struct teb *teb_current(void);
struct teb *teb_new(void *stack_base, void *stack_limit);
void teb_set(struct teb *t);
void tls_init_thread(struct teb *t);
void tls_detach_thread(struct teb *t);

// --- the process ---

extern int win_argc;
extern char **win_argv;
extern const char *exe_path;

void win_exit(int code) __attribute__((noreturn));
void set_last_error(DWORD e);
void crt_init(void);
void crt_flush_all(void);

// --- strings ---

size_t w16len(const wchar16 *s);
char *w16_to_utf8(const wchar16 *s, long n); // n < 0: up to the 0; malloc'd
wchar16 *utf8_to_w16(const char *s, long n); // malloc'd
char *win_path(const char *p);                // "C:\x\y" -> "/x/y", malloc'd

// msvcrt-style formatting (fmt.c): wide selects wprintf's meaning of %s/%c
struct outbuf {
    char *buf;
    size_t len, cap;
};
int win_format(struct outbuf *o, const char *fmt, __builtin_ms_va_list ap, int wide);
void ob_putc(struct outbuf *o, char c);
void ob_puts(struct outbuf *o, const char *s, size_t n);

// msvcrt-style scanning: get returns the next char or -1, unget pushes one back
struct scan_src {
    int (*get)(struct scan_src *);
    void (*unget)(struct scan_src *, int c);
    const char *s; // a string source
    void *f;       // a FILE source
};
int win_scan(struct scan_src *src, const char *fmt, __builtin_ms_va_list ap);

// Windows errors
#define ERROR_SUCCESS 0
#define ERROR_INVALID_FUNCTION 1
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_NO_MORE_FILES 18
#define ERROR_FILE_EXISTS 80
#define ERROR_INVALID_PARAMETER 87
#define ERROR_INSUFFICIENT_BUFFER 122
#define ERROR_MOD_NOT_FOUND 126
#define ERROR_PROC_NOT_FOUND 127
#define ERROR_ALREADY_EXISTS 183
#define ERROR_ENVVAR_NOT_FOUND 203
#define ERROR_CALL_NOT_IMPLEMENTED 120
DWORD errno_to_win(int e);

// handles (kernel32.c)
int handle_fd(HANDLE h); // the file descriptor behind a file handle, or -1
