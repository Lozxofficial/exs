// Process start and exit: sets up thread-local storage, the environment
// and stdio, runs constructors and main, then exit handlers, destructors
// and stdio flushing.
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "pthread_impl.h"
#include "syscall.h"

char **environ;
const char *__progname = "";

int main(int argc, char **argv, char **envp);
void __stdio_exit(void);
void __run_atexit(void);
void __run_thread_atexit(void);
void __cov_flush(void);

// Filled in by the linker in static programs (absent: no constructors).
typedef void (*init_fn)(int, char **, char **);
typedef void (*fini_fn)(void);
extern init_fn __preinit_array_start[] __attribute__((weak, visibility("hidden")));
extern init_fn __preinit_array_end[] __attribute__((weak, visibility("hidden")));
extern init_fn __init_array_start[] __attribute__((weak, visibility("hidden")));
extern init_fn __init_array_end[] __attribute__((weak, visibility("hidden")));
extern fini_fn __fini_array_start[] __attribute__((weak, visibility("hidden")));
extern fini_fn __fini_array_end[] __attribute__((weak, visibility("hidden")));

_Noreturn void _exit(int code) {
    for (;;) __sc1(SYS_exit_group, code);
}

_Noreturn void _Exit(int code) { _exit(code); }

_Noreturn void exit(int code) {
    __run_thread_atexit();
    __run_atexit();
    for (fini_fn *f = __fini_array_end; f > __fini_array_start;) (*--f)();
    __stdio_exit();
    __cov_flush();
    _exit(code);
}

_Noreturn void __libc_start(long *sp) {
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    environ = argv + argc + 1;
    long *auxv = (long *)environ;
    while (*auxv) auxv++;
    __tls_setup_main(auxv + 1); // first: errno lives in thread-local storage
    if (argc > 0 && argv[0]) {
        const char *slash = strrchr(argv[0], '/');
        __progname = slash ? slash + 1 : argv[0];
    }
    for (init_fn *f = __preinit_array_start; f < __preinit_array_end; f++) (*f)(argc, argv, environ);
    for (init_fn *f = __init_array_start; f < __init_array_end; f++) (*f)(argc, argv, environ);
    exit(main(argc, argv, environ));
}
