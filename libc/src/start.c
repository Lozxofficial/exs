// Process start and exit: sets up the environment and stdio, runs main,
// then atexit handlers and stdio flushing.
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "syscall.h"

char **environ;
int errno;
const char *__progname = "";

int main(int argc, char **argv, char **envp);
void __stdio_exit(void);

#define ATEXIT_MAX 32
static void (*atexit_fns[ATEXIT_MAX])(void);
static int atexit_count;

int atexit(void (*fn)(void)) {
    if (atexit_count == ATEXIT_MAX) return -1;
    atexit_fns[atexit_count++] = fn;
    return 0;
}

_Noreturn void _exit(int code) {
    for (;;) __sc1(SYS_exit_group, code);
}

_Noreturn void _Exit(int code) { _exit(code); }

_Noreturn void exit(int code) {
    while (atexit_count) atexit_fns[--atexit_count]();
    __stdio_exit();
    _exit(code);
}

_Noreturn void __libc_start(long *sp) {
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    environ = argv + argc + 1;
    if (argc > 0 && argv[0]) {
        const char *slash = strrchr(argv[0], '/');
        __progname = slash ? slash + 1 : argv[0];
    }
    exit(main(argc, argv, environ));
}
