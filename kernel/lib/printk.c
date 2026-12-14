// Minimal printf: %d %i %u %x %X %p %s %c %%, with '-', '0', width, precision
// (strings only) and the l / ll / z length modifiers.
#include "kernel.h"
#include "dev/console.h"
#include "arch.h"
#include "lib/spinlock.h"

struct out {
    char *buf;
    size_t size, len;
};

static void emit(struct out *o, char c) {
    if (o->len + 1 < o->size) o->buf[o->len] = c;
    o->len++;
}

static void emit_num(struct out *o, uint64_t v, int base, int upper, int neg, int width, int zero,
                     int left) {
    char tmp[24];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    do {
        tmp[n++] = digits[v % base];
        v /= base;
    } while (v);
    int total = n + neg;
    if (neg && zero) emit(o, '-');
    if (!left)
        for (; total < width; total++) emit(o, zero ? '0' : ' ');
    if (neg && !zero) emit(o, '-');
    while (n) emit(o, tmp[--n]);
    if (left)
        for (; total < width; total++) emit(o, ' ');
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct out o = {buf, size, 0};
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            emit(&o, *fmt);
            continue;
        }
        fmt++;
        int left = 0, zero = 0, width = 0, lng = 0;
        for (;; fmt++) {
            if (*fmt == '-') left = 1;
            else if (*fmt == '0') zero = 1;
            else break;
        }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        int prec = -1;
        if (*fmt == '.') {
            prec = 0;
            for (fmt++; *fmt >= '0' && *fmt <= '9'; fmt++) prec = prec * 10 + (*fmt - '0');
        }
        while (*fmt == 'l' || *fmt == 'z') lng++, fmt++;

        switch (*fmt) {
        case 'd':
        case 'i': {
            int64_t v = lng ? va_arg(ap, int64_t) : va_arg(ap, int);
            emit_num(&o, v < 0 ? -(uint64_t)v : (uint64_t)v, 10, 0, v < 0, width, zero, left);
            break;
        }
        case 'u':
            emit_num(&o, lng ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 10, 0, 0, width, zero, left);
            break;
        case 'x':
        case 'X':
            emit_num(&o, lng ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 16, *fmt == 'X', 0, width,
                     zero, left);
            break;
        case 'p':
            emit(&o, '0');
            emit(&o, 'x');
            emit_num(&o, (uint64_t)va_arg(ap, void *), 16, 0, 0, 16, 1, 0);
            break;
        case 'c':
            emit(&o, (char)va_arg(ap, int));
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = 0;
            while (s[len] && (prec < 0 || len < prec)) len++;
            if (!left)
                for (int i = len; i < width; i++) emit(&o, ' ');
            for (int i = 0; i < len; i++) emit(&o, s[i]);
            if (left)
                for (int i = len; i < width; i++) emit(&o, ' ');
            break;
        }
        case '%':
            emit(&o, '%');
            break;
        case 0:
            fmt--;
            break;
        default:
            emit(&o, '%');
            emit(&o, *fmt);
        }
    }
    if (size) buf[o.len < size ? o.len : size - 1] = 0;
    return (int)o.len;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

// The kernel log: the last KLOG_SIZE bytes kprintf wrote, for /proc/kmsg and
// dmesg (the boot messages scroll away, or are under the desktop, on a real
// machine).
#define KLOG_SIZE 65536
static char klog[KLOG_SIZE];
static uint64_t klog_total; // bytes ever written

static void klog_append(const char *s, int n) {
    uint64_t fl = irq_save();
    for (int i = 0; i < n; i++) klog[klog_total++ % KLOG_SIZE] = s[i];
    irq_restore(fl);
}

uint64_t klog_read(char *buf, uint64_t off, uint64_t len) {
    uint64_t fl = irq_save();
    uint64_t start = klog_total > KLOG_SIZE ? klog_total - KLOG_SIZE : 0, size = klog_total - start, n = 0;
    if (off < size) {
        n = size - off < len ? size - off : len;
        for (uint64_t i = 0; i < n; i++) buf[i] = klog[(start + off + i) % KLOG_SIZE];
    }
    irq_restore(fl);
    return n;
}

void kprintf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
    klog_append(buf, n);
    console_write(buf, n);
}

noreturn void panic(const char *fmt, ...) {
    irq_disable();
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fbcon_set_color(0xFFFFFF, 0xA01010);
    kprintf("\n*** KERNEL PANIC: %s\n", buf);
    halt_forever();
}
