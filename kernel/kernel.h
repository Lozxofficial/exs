// Common kernel declarations: freestanding libc bits, logging, panic.
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define noreturn _Noreturn

// lib.c
void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
bool str_has_word(const char *s, const char *word);

// main.c: the command line the loader passed (include/bootinfo.h), and
// whether it asks for safe mode, and whether it asks for the developer
// tools (the word "dev", which `make run` and the boot tests pass).
const char *boot_cmdline(void);
bool safe_mode(void);
bool dev_mode(void);

// arch/fwcfg.c: reads a named file of QEMU's fw_cfg device into buf (at most
// max bytes) and returns its length, or -1 when not under QEMU or no such file.
int fwcfg_read_file(const char *name, char *buf, uint32_t max);

// printk.c: writes to the serial port and the framebuffer console.
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
// Copies the kernel log (what kprintf wrote, the last 64 KiB) from offset off.
uint64_t klog_read(char *buf, uint64_t off, uint64_t len);
void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
noreturn void panic(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static inline noreturn void halt_forever(void) {
#if defined(__aarch64__)
    for (;;) __asm__ volatile("msr daifset, #0xf; wfi");
#else
    for (;;) __asm__ volatile("cli; hlt");
#endif
}
