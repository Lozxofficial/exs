// A Windows program without any C runtime, built with clang and lld-link
// (exs's own toolchain) for the MSVC target: it imports kernel32.dll, the
// Universal CRT's printf (api-ms-win-crt-stdio-l1-1-0.dll) and a function
// from greet.dll, a DLL that comes beside it. Checks exwin's loader:
// relocations, imports by name, a DLL with its own relocations and
// DllMain, LoadLibrary and GetProcAddress, and the exit code.
#include <stdarg.h>
#include <stddef.h>

#define IMPORT __declspec(dllimport)
typedef void *HANDLE;
typedef unsigned long DWORD;

IMPORT HANDLE __stdcall GetStdHandle(DWORD);
IMPORT int __stdcall WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
IMPORT char *__stdcall GetCommandLineA(void);
IMPORT void __stdcall ExitProcess(unsigned);
IMPORT HANDLE __stdcall LoadLibraryA(const char *);
IMPORT void *__stdcall GetProcAddress(HANDLE, const char *);
IMPORT void *__acrt_iob_func(unsigned);
IMPORT int __stdio_common_vfprintf(unsigned long long, void *, const char *, void *, va_list);
IMPORT const char *greet(const char *who);

static int print(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = __stdio_common_vfprintf(0, __acrt_iob_func(1), fmt, NULL, ap);
    va_end(ap);
    return r;
}

static const char *volatile table[] = {"relocated", "pointers"}; // needs base relocations

void mainCRTStartup(void) {
    DWORD n;
    WriteFile(GetStdHandle((DWORD)-11), "hello from Windows\n", 19, &n, NULL);
    print("%s %s, %d + %d = %d, cmdline \"%s\"\n", table[0], table[1], 20, 22, 20 + 22, GetCommandLineA());
    print("%s\n", greet("exs"));
    HANDLE dll = LoadLibraryA("greet.dll");
    int (*twice)(int) = (int (*)(int))GetProcAddress(dll, "twice");
    print("GetProcAddress: twice(21) = %d\n", twice ? twice(21) : -1);
    ExitProcess(42);
}
