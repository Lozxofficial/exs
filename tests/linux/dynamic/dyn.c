// A dynamically linked C program, built on the host against its glibc and
// run unmodified on exs: the kernel starts glibc's ld.so (the program's
// PT_INTERP), which maps libc.so.6 and relocates everything. Then dlopen of
// another library at run time, thread-local storage, threads and
// environment/locale basics. Prints one line per check and "dyn: all passed".
#define _GNU_SOURCE
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <unistd.h>

static int failures;

static void check(int ok, const char *what) {
    printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) failures++;
}

static __thread int tls = 7;

static void *worker(void *arg) {
    tls += (int)(long)arg; // each thread has its own copy
    return (void *)(long)tls;
}

static int count_objects(struct dl_phdr_info *info, size_t size, void *data) {
    (*(int *)data)++;
    return 0;
}

int main(int argc, char **argv) {
    check(main != 0 && (unsigned long)&main > 0x10000, "position-independent main runs");
    check(getauxval(AT_PAGESZ) == 4096, "auxv: AT_PAGESZ");
    check(getauxval(AT_BASE) != 0, "auxv: AT_BASE names the interpreter");
    check(getauxval(AT_ENTRY) != 0 && getauxval(AT_PHDR) != 0, "auxv: AT_ENTRY and AT_PHDR");
    const char *plat = (const char *)getauxval(AT_PLATFORM);
    check(plat && !strcmp(plat, "x86_64"), "auxv: AT_PLATFORM");

    int objects = 0;
    dl_iterate_phdr(count_objects, &objects);
    check(objects >= 3, "dl_iterate_phdr sees the program, libc and ld.so");

    void *m = dlopen("libm.so.6", RTLD_NOW);
    double (*cosp)(double) = m ? (double (*)(double))dlsym(m, "cos") : 0;
    check(cosp && cosp(0.0) == 1.0, "dlopen and dlsym of libm at run time");
    Dl_info info;
    check(cosp && dladdr((void *)cosp, &info) && strstr(info.dli_fname, "libm"), "dladdr names the library");
    if (m) dlclose(m);
    check(dlopen("libnothere.so.9", RTLD_NOW) == 0 && dlerror(), "dlopen of a missing library fails cleanly");

    pthread_t t[4];
    long sum = 0;
    for (long i = 0; i < 4; i++) pthread_create(&t[i], 0, worker, (void *)i);
    for (int i = 0; i < 4; i++) {
        void *r;
        pthread_join(t[i], &r);
        sum += (long)r;
    }
    check(sum == 7 * 4 + 0 + 1 + 2 + 3 && tls == 7, "threads with thread-local storage");

    char *buf = malloc(1 << 20);
    memset(buf, 1, 1 << 20);
    check(buf[12345] == 1, "malloc of 1 MiB");
    free(buf);
    setenv("EXS_DYN", "yes", 1);
    check(!strcmp(getenv("EXS_DYN"), "yes"), "setenv and getenv");
    char out[64];
    snprintf(out, sizeof(out), "%.3f %s", 3.14159, argv[0] ? "argv" : "");
    check(!strcmp(out, "3.142 argv"), "printf of a double");

    printf(failures ? "dyn: %d FAILED\n" : "dyn: all passed\n", failures);
    return failures != 0;
}
