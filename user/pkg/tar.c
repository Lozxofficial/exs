// Reading ustar archives held in memory.
#include <stdlib.h>
#include <string.h>
#include "pkg.h"

static uint64_t octal(const char *s, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n && s[i]; i++)
        if (s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i] - '0');
    return v;
}

int tar_list(const uint8_t *tar, size_t len, struct tar_entry **out) {
    struct tar_entry *list = 0;
    int n = 0, cap = 0;
    size_t pos = 0;
    while (pos + 512 <= len) {
        const char *h = (const char *)tar + pos;
        if (!h[0]) break; // end-of-archive block
        unsigned sum = 0;
        for (int i = 0; i < 512; i++) sum += i >= 148 && i < 156 ? ' ' : (uint8_t)h[i];
        if (sum != octal(h + 148, 8)) {
            free(list);
            return -1;
        }
        uint64_t size = octal(h + 124, 12);
        if (pos + 512 + size > len) {
            free(list);
            return -1;
        }
        if (n == cap) {
            cap = cap ? cap * 2 : 32;
            struct tar_entry *bigger = realloc(list, cap * sizeof(*list));
            if (!bigger) {
                free(list);
                return -1;
            }
            list = bigger;
        }
        struct tar_entry *e = &list[n++];
        char name[101] = {0}, prefix[156] = {0};
        memcpy(name, h, 100);
        if (!memcmp(h + 257, "ustar", 5)) memcpy(prefix, h + 345, 155);
        if (prefix[0]) {
            size_t pl = strlen(prefix);
            memcpy(e->path, prefix, pl);
            e->path[pl] = '/';
            memcpy(e->path + pl + 1, name, strlen(name) + 1);
        } else {
            memcpy(e->path, name, sizeof(name));
        }
        // drop "./" prefixes and trailing slashes
        char *p = e->path;
        while (p[0] == '.' && p[1] == '/') memmove(p, p + 2, strlen(p + 2) + 1);
        size_t pl = strlen(p);
        while (pl && p[pl - 1] == '/') p[--pl] = 0;
        e->type = h[156] ? h[156] : '0';
        e->mode = octal(h + 100, 8);
        e->data = tar + pos + 512;
        e->size = size;
        pos += 512 + ((size + 511) & ~511ULL);
    }
    *out = list;
    return n;
}
