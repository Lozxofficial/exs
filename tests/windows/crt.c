// Checks for exwin, built on the host with MinGW-w64 (x86_64-w64-mingw32-gcc)
// against msvcrt.dll, as Windows programs are, and run unmodified on exs:
// MinGW's own C runtime startup, printf's Windows formats, the heap, files,
// thread-local storage, threads and their locks, the environment, time,
// UTF-16 conversion and qsort with a callback. Prints one line per check and
// "crt: all passed" at the end.
#include <ctype.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <windows.h>

static int failures;

static void check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) failures++;
}

static __thread int tls_value = 5;
static CRITICAL_SECTION cs;
static volatile LONG counter;
static HANDLE ready;

static DWORD WINAPI worker(void *arg) {
    tls_value = (int)(INT_PTR)arg; // each thread has its own copy
    for (int i = 0; i < 1000; i++) {
        EnterCriticalSection(&cs);
        counter++;
        LeaveCriticalSection(&cs);
    }
    SetEvent(ready);
    return tls_value * 2;
}

static int by_value(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static jmp_buf jb;
static void jump_back(void) { longjmp(jb, 7); }

int main(int argc, char **argv) {
    char buf[256];

    check(argc == 3 && !strcmp(argv[1], "one") && !strcmp(argv[2], "two words"), "argc and argv from the command line");
    snprintf(buf, sizeof buf, "%d|%5.2f|%-4s|%x|%I64d|%lld|%ld|%c|%%", -42, 3.14159, "ab", 255,
             (long long)1 << 40, -9000000000LL, (long)-7, 'z');
    check(!strcmp(buf, "-42| 3.14|ab  |ff|1099511627776|-9000000000|-7|z|%"), "printf with Windows formats (%I64d, 32-bit long)");
    check(sizeof(long) == 4 && sizeof(wchar_t) == 2, "Windows type sizes (long is 32 bits, wchar_t 16)");

    char *p = malloc(1 << 20);
    memset(p, 'x', 1 << 20);
    p = realloc(p, 2 << 20);
    check(p && p[(1 << 20) - 1] == 'x', "malloc and realloc of a megabyte");
    free(p);

    FILE *f = fopen("exwin-test.txt", "w");
    fprintf(f, "line %d\n", 1);
    fputs("second line\n", f);
    fclose(f);
    f = fopen("exwin-test.txt", "r");
    char l1[64] = "", l2[64] = "";
    fgets(l1, sizeof l1, f);
    fgets(l2, sizeof l2, f);
    fclose(f);
    check(!strcmp(l1, "line 1\n") && !strcmp(l2, "second line\n"), "fopen, fprintf and fgets");

    HANDLE h = CreateFileA("exwin-test.txt", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    DWORD got = 0;
    ReadFile(h, buf, 6, &got, NULL);
    LARGE_INTEGER size;
    GetFileSizeEx(h, &size);
    CloseHandle(h);
    check(h != INVALID_HANDLE_VALUE && got == 6 && !memcmp(buf, "line 1", 6) && size.QuadPart == 19,
          "CreateFile, ReadFile and GetFileSizeEx");
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA("exwin-*.txt", &fd);
    check(fh != INVALID_HANDLE_VALUE && !strcmp(fd.cFileName, "exwin-test.txt"), "FindFirstFile with a wildcard");
    FindClose(fh);
    DeleteFileA("exwin-test.txt");
    check(GetFileAttributesA("exwin-test.txt") == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND,
          "DeleteFile, and GetLastError after a missing file");

    check(tls_value == 5, "thread-local storage starts with its initial value");
    InitializeCriticalSection(&cs);
    ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE t[4];
    for (int i = 0; i < 4; i++) t[i] = CreateThread(NULL, 0, worker, (void *)(INT_PTR)(i + 10), 0, NULL);
    WaitForMultipleObjects(4, t, TRUE, INFINITE);
    DWORD code = 0;
    GetExitCodeThread(t[3], &code);
    check(counter == 4000 && code == 26 && tls_value == 5, "4 threads, a critical section and per-thread TLS");
    check(WaitForSingleObject(ready, 0) == WAIT_OBJECT_0, "an event set by another thread");

    SetEnvironmentVariableA("EXWIN_TEST", "hello");
    check(GetEnvironmentVariableA("EXWIN_TEST", buf, sizeof buf) == 5 && !strcmp(getenv("EXWIN_TEST"), "hello"),
          "the environment through kernel32 and getenv");

    DWORD t0 = GetTickCount();
    Sleep(50);
    LARGE_INTEGER q, freq;
    QueryPerformanceCounter(&q);
    QueryPerformanceFrequency(&freq);
    check(GetTickCount() - t0 >= 40 && freq.QuadPart > 0 && time(NULL) > 1600000000, "Sleep, tick count, time()");

    wchar_t w[32];
    int n = MultiByteToWideChar(CP_UTF8, 0, "h\xc3\xa9llo", -1, w, 32);
    char back[32];
    WideCharToMultiByte(CP_UTF8, 0, w, -1, back, sizeof back, NULL, NULL);
    check(n == 6 && w[1] == 0xE9 && !strcmp(back, "h\xc3\xa9llo"), "UTF-8 to UTF-16 and back");

    int nums[] = {5, 3, 9, 1, 7, 2, 8, 6, 4, 0};
    qsort(nums, 10, sizeof(int), by_value);
    int sorted = 1;
    for (int i = 0; i < 10; i++) sorted &= nums[i] == i;
    check(sorted, "qsort calls the program's compare function");

    int r = setjmp(jb);
    if (!r) jump_back();
    check(r == 7, "setjmp and longjmp");

    void *mem = VirtualAlloc(NULL, 1 << 16, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ((char *)mem)[65535] = 1;
    check(mem && VirtualFree(mem, 0, MEM_RELEASE), "VirtualAlloc and VirtualFree");

    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    check(k32 && GetProcAddress(k32, "GetTickCount") && !GetProcAddress(k32, "NoSuchFunction"),
          "GetModuleHandle and GetProcAddress");
    check(GetModuleFileNameA(NULL, buf, sizeof buf) && strstr(buf, "crt.exe"), "GetModuleFileName names the program");
    check(isalpha('a') && !isdigit('a') && toupper('q') == 'Q', "ctype");

    if (failures) printf("crt: %d FAILED\n", failures);
    else printf("crt: all passed\n");
    return failures ? 1 : 0;
}
