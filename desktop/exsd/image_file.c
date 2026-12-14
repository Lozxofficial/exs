// Reading a picture file (image.h). Used by exsd, Settings and wallpaper.
#include <stdio.h>
#include <stdlib.h>
#include "image.h"

int image_load(const char *path, struct image *out, const char **err) {
    *out = (struct image){0, 0, 0};
    FILE *f = fopen(path, "rb");
    if (!f) {
        *err = "the file can't be opened";
        return -1;
    }
    size_t cap = 1 << 16, n = 0;
    uint8_t *buf = malloc(cap);
    size_t got;
    while (buf && (got = fread(buf + n, 1, cap - n, f)) > 0) {
        n += got;
        if (n == cap) {
            if (cap >= IMAGE_MAX_FILE) {
                free(buf);
                fclose(f);
                *err = "the file is too big (64 MiB at most)";
                return -1;
            }
            uint8_t *b = realloc(buf, cap * 2);
            if (!b) free(buf);
            buf = b, cap *= 2;
        }
    }
    fclose(f);
    if (!buf) {
        *err = "not enough memory for the picture";
        return -1;
    }
    int r = image_decode(buf, n, out, err);
    free(buf);
    return r;
}
