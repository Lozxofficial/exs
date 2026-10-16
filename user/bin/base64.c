// base64 [-d] [file]: encode to base64 (lines of 76), or decode with -d
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void encode(FILE *f) {
    unsigned char in[3];
    size_t n;
    int col = 0;
    while ((n = fread(in, 1, 3, f)) > 0) {
        if (n < 3) memset(in + n, 0, 3 - n);
        char out[4] = {abc[in[0] >> 2], abc[(in[0] & 3) << 4 | in[1] >> 4], abc[(in[1] & 15) << 2 | in[2] >> 6],
                       abc[in[2] & 63]};
        if (n < 3) out[3] = '=';
        if (n < 2) out[2] = '=';
        fwrite(out, 1, 4, stdout);
        if ((col += 4) == 76) putchar('\n'), col = 0;
        if (n < 3) break;
    }
    if (col) putchar('\n');
}

static int decode(FILE *f) {
    unsigned acc = 0;
    int bits = 0, c;
    while ((c = fgetc(f)) != EOF) {
        if (c == '=') break;
        const char *p = c ? strchr(abc, c) : 0;
        if (!p) {
            if (c == '\n' || c == '\r' || c == ' ') continue;
            fprintf(stderr, "base64: invalid input\n");
            return 1;
        }
        acc = acc << 6 | (unsigned)(p - abc);
        if ((bits += 6) >= 8) {
            bits -= 8;
            putchar((acc >> bits) & 0xff);
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    int dec = 0, opt;
    while ((opt = getopt(argc, argv, "d")) != -1) {
        if (opt != 'd') return 2;
        dec = 1;
    }
    FILE *f = stdin;
    if (optind < argc && strcmp(argv[optind], "-") && !(f = fopen(argv[optind], "r"))) {
        fprintf(stderr, "base64: %s: %s\n", argv[optind], strerror(errno));
        return 1;
    }
    if (dec) return decode(f);
    encode(f);
    return 0;
}
