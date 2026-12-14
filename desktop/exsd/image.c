// Pictures for the wallpaper (image.h): BMP, PNG and PPM decoders written for
// exs, and scaling a picture onto the screen.
#include "image.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "../../user/pkg/pkg.h" // inflate(), for PNG's zlib streams

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static uint32_t argb(unsigned a, unsigned r, unsigned g, unsigned b) {
    return (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | b;
}

// Pixels for a w x h picture, or 0 (with *err) when it is too big or empty.
static uint32_t *alloc_pixels(long w, long h, const char **err) {
    if (w <= 0 || h <= 0) {
        *err = "the picture has no pixels";
        return 0;
    }
    if (w > IMAGE_MAX_SIDE || h > IMAGE_MAX_SIDE) {
        *err = "the picture is too big (8192 pixels a side at most)";
        return 0;
    }
    uint32_t *px = malloc((size_t)w * h * 4);
    if (!px) *err = "not enough memory for the picture";
    return px;
}

void image_free(struct image *img) {
    free(img->px);
    img->px = 0;
    img->w = img->h = 0;
}

// --- BMP --------------------------------------------------------------------------------------------

// One colour channel of a bit field: where it starts and how many bits it has.
struct field {
    uint32_t mask;
    int shift, bits;
};

static struct field field(uint32_t mask) {
    struct field f = {mask, 0, 0};
    if (!mask) return f;
    while (!(mask >> f.shift & 1)) f.shift++;
    while (f.shift + f.bits < 32 && mask >> (f.shift + f.bits) & 1) f.bits++;
    return f;
}

static unsigned field_get(const struct field *f, uint32_t v) {
    if (!f->bits) return 0;
    uint32_t x = (v & f->mask) >> f->shift, max = f->bits >= 32 ? 0xFFFFFFFFu : (1u << f->bits) - 1;
    if (f->bits > 8) return x >> (f->bits - 8);
    return (unsigned)(x * 255 / max);
}

static int bmp(const uint8_t *d, size_t n, struct image *out, const char **err) {
    if (n < 26) goto truncated;
    uint32_t off = le32(d + 10), hsize = le32(d + 14);
    long w, h;
    int bpp;
    uint32_t comp = 0, used = 0, pal_entry = 4;
    if (hsize == 12) { // OS/2 BITMAPCOREHEADER
        w = le16(d + 18), h = le16(d + 20), bpp = le16(d + 24);
        pal_entry = 3;
    } else if (hsize >= 40) {
        if (n < 54) goto truncated;
        w = (int32_t)le32(d + 18), h = (int32_t)le32(d + 22), bpp = le16(d + 28);
        comp = le32(d + 30), used = le32(d + 46);
    } else {
        *err = "unknown kind of BMP";
        return -1;
    }
    bool top_down = h < 0;
    if (top_down) h = -h;
    if (comp == 1 || comp == 2) {
        *err = "compressed (RLE) BMP pictures are not supported";
        return -1;
    }
    if (comp != 0 && comp != 3 && comp != 6) {
        *err = "unsupported BMP compression";
        return -1;
    }
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) {
        *err = "unsupported BMP colour depth";
        return -1;
    }
    // the colour masks: after the 40-byte header, or inside a bigger one
    struct field fr, fg, fb, fa = {0, 0, 0};
    size_t pal = 14 + hsize;
    if (comp == 3 || comp == 6) {
        if (bpp != 16 && bpp != 32) {
            *err = "unsupported BMP colour depth";
            return -1;
        }
        size_t m = 14 + 40;
        if (n < m + (comp == 6 || hsize >= 56 ? 16 : 12)) goto truncated;
        fr = field(le32(d + m)), fg = field(le32(d + m + 4)), fb = field(le32(d + m + 8));
        if (comp == 6 || hsize >= 56) fa = field(le32(d + m + 12));
        if (hsize == 40) pal += comp == 6 ? 16 : 12;
    } else if (bpp == 16) {
        fr = field(0x7C00), fg = field(0x03E0), fb = field(0x001F);
    } else {
        fr = field(0xFF0000), fg = field(0xFF00), fb = field(0xFF);
    }
    // the palette
    uint32_t colors[256];
    int ncolors = 0;
    if (bpp <= 8) {
        ncolors = used && used < (1u << bpp) ? (int)used : 1 << bpp;
        for (int i = 0; i < ncolors; i++) {
            size_t p = pal + (size_t)i * pal_entry;
            if (p + 3 > n) {
                ncolors = i;
                break;
            }
            colors[i] = argb(255, d[p + 2], d[p + 1], d[p]);
        }
    }
    if (w <= 0 || h <= 0 || w > IMAGE_MAX_SIDE || h > IMAGE_MAX_SIDE) {
        *err = w <= 0 || h <= 0 ? "the picture has no pixels" : "the picture is too big (8192 pixels a side at most)";
        return -1;
    }
    size_t stride = ((size_t)w * bpp + 31) / 32 * 4;
    if (off > n || n - off < stride * h) goto truncated;
    uint32_t *px = alloc_pixels(w, h, err);
    if (!px) return -1;
    bool any_alpha = false;
    for (long y = 0; y < h; y++) {
        const uint8_t *row = d + off + stride * (top_down ? y : h - 1 - y);
        uint32_t *o = px + y * w;
        for (long x = 0; x < w; x++) {
            uint32_t c;
            if (bpp <= 8) {
                unsigned i = (row[x * bpp / 8] >> (8 - bpp - (x * bpp) % 8)) & ((1u << bpp) - 1);
                c = (int)i < ncolors ? colors[i] : argb(255, 0, 0, 0);
            } else if (bpp == 24) {
                const uint8_t *p = row + x * 3;
                c = argb(255, p[2], p[1], p[0]);
            } else {
                uint32_t v = bpp == 16 ? le16(row + x * 2) : le32(row + x * 4);
                unsigned a = fa.bits ? field_get(&fa, v) : 255;
                if (fa.bits && a) any_alpha = true;
                c = argb(a, field_get(&fr, v), field_get(&fg, v), field_get(&fb, v));
            }
            o[x] = c;
        }
    }
    if (fa.bits && !any_alpha) // an alpha channel that is all zero: writers that never filled it in
        for (long i = 0; i < w * h; i++) px[i] |= 0xFF000000;
    *out = (struct image){(int)w, (int)h, px};
    return 0;
truncated:
    *err = "the BMP file is cut short";
    return -1;
}

// --- PNG --------------------------------------------------------------------------------------------

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

// Undoes the filter of one row of len bytes (bpp bytes a pixel, at least 1); prev is the row above or 0.
static int unfilter(int type, uint8_t *row, const uint8_t *prev, size_t len, int bpp) {
    for (size_t i = 0; i < len; i++) {
        int a = i >= (size_t)bpp ? row[i - bpp] : 0, b = prev ? prev[i] : 0;
        int c = prev && i >= (size_t)bpp ? prev[i - bpp] : 0;
        switch (type) {
        case 0: return 0;
        case 1: row[i] += a; break;
        case 2: row[i] += b; break;
        case 3: row[i] += (a + b) / 2; break;
        case 4: row[i] += paeth(a, b, c); break;
        default: return -1;
        }
    }
    return 0;
}

// Sample i of a row with depth bits a sample.
static unsigned sample(const uint8_t *row, long i, int depth) {
    if (depth == 8) return row[i];
    if (depth == 16) return row[2 * i] << 8 | row[2 * i + 1];
    long bit = i * depth;
    return (row[bit / 8] >> (8 - depth - bit % 8)) & ((1u << depth) - 1);
}

struct png {
    long w, h;
    int depth, type, channels;
    uint32_t palette[256]; // with tRNS's alpha
    int npalette;
    bool interlaced;
    bool has_key;              // tRNS for grey and colour: the transparent colour
    unsigned key[3];
};

// The pixel of a decoded row at i.
static uint32_t png_pixel(const struct png *p, const uint8_t *row, long i) {
    int d = p->depth, ch = p->channels;
    unsigned max = (1u << d) - 1;
    unsigned s[4] = {0, 0, 0, 0};
    for (int k = 0; k < ch; k++) s[k] = sample(row, i * ch + k, d);
    // to 8 bits: the high byte of 16-bit samples, low depths stretched to 0..255
    unsigned v[4] = {0, 0, 0, 0};
    for (int k = 0; k < ch; k++) v[k] = d == 16 ? s[k] >> 8 : d == 8 ? s[k] : s[k] * 255 / max;
    switch (p->type) {
    case 0: return argb(p->has_key && s[0] == p->key[0] ? 0 : 255, v[0], v[0], v[0]);
    case 2:
        return argb(p->has_key && s[0] == p->key[0] && s[1] == p->key[1] && s[2] == p->key[2] ? 0 : 255, v[0], v[1],
                    v[2]);
    case 3: return (int)s[0] < p->npalette ? p->palette[s[0]] : argb(255, 0, 0, 0);
    case 4: return argb(v[1], v[0], v[0], v[0]);
    default: return argb(v[3], v[0], v[1], v[2]);
    }
}

static int png(const uint8_t *d, size_t n, struct image *out, const char **err) {
    struct png p;
    memset(&p, 0, sizeof(p));
    bool header = false;
    uint8_t *z = 0; // the IDAT chunks, joined
    size_t zlen = 0, zcap = 0;
    size_t pos = 8;
    for (;;) {
        if (n - pos < 12) {
            *err = "the PNG file is cut short";
            goto fail;
        }
        uint32_t len = be32(d + pos);
        const uint8_t *type = d + pos + 4, *c = d + pos + 8;
        if (len > n - pos - 12) {
            *err = "the PNG file is cut short";
            goto fail;
        }
        pos += 12 + (size_t)len;
        if (!memcmp(type, "IHDR", 4)) {
            if (len < 13) {
                *err = "bad PNG header";
                goto fail;
            }
            p.w = be32(c), p.h = be32(c + 4), p.depth = c[8], p.type = c[9];
            static const int channels[7] = {1, 0, 3, 1, 2, 0, 4};
            int dp = p.depth;
            bool ok = p.type <= 6 && channels[p.type] && c[10] == 0 && c[11] == 0 && c[12] <= 1 &&
                      (dp == 1 || dp == 2 || dp == 4 || dp == 8 || dp == 16) &&
                      (p.type == 0 || (p.type == 3 ? dp <= 8 : dp >= 8));
            if (!ok) {
                *err = "unsupported PNG format";
                goto fail;
            }
            p.channels = channels[p.type];
            p.interlaced = c[12];
            header = true;
        } else if (!header) {
            *err = "bad PNG header";
            goto fail;
        } else if (!memcmp(type, "PLTE", 4)) {
            p.npalette = len / 3 > 256 ? 256 : (int)(len / 3);
            for (int i = 0; i < p.npalette; i++) p.palette[i] = argb(255, c[i * 3], c[i * 3 + 1], c[i * 3 + 2]);
        } else if (!memcmp(type, "tRNS", 4)) {
            if (p.type == 3) {
                for (uint32_t i = 0; i < len && i < 256; i++) p.palette[i] = (p.palette[i] & 0xFFFFFF) | (uint32_t)c[i] << 24;
            } else if (p.type == 0 && len >= 2) {
                p.has_key = true, p.key[0] = c[0] << 8 | c[1];
            } else if (p.type == 2 && len >= 6) {
                p.has_key = true;
                for (int k = 0; k < 3; k++) p.key[k] = c[2 * k] << 8 | c[2 * k + 1];
            }
        } else if (!memcmp(type, "IDAT", 4)) {
            if (zlen + len > zcap) {
                size_t cap = zcap ? zcap : 65536;
                while (cap < zlen + len) cap *= 2;
                uint8_t *b = realloc(z, cap);
                if (!b) {
                    *err = "not enough memory for the picture";
                    goto fail;
                }
                z = b, zcap = cap;
            }
            memcpy(z + zlen, c, len);
            zlen += len;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        } else if (!(type[0] & 0x20)) { // a critical chunk this decoder doesn't know
            *err = "unsupported PNG format";
            goto fail;
        }
    }
    bool interlaced = p.interlaced;
    if (!header || !zlen) {
        *err = "the PNG file has no pixels";
        goto fail;
    }
    if (p.type == 3 && !p.npalette) {
        *err = "the PNG file has no palette";
        goto fail;
    }
    // the zlib wrapper around the DEFLATE stream: method 8, no preset dictionary
    if (zlen < 3 || (z[0] & 0x0F) != 8 || (z[0] << 8 | z[1]) % 31 || z[1] & 0x20) {
        *err = "the PNG file's pixels are not compressed the usual way";
        goto fail;
    }
    uint32_t *px = alloc_pixels(p.w, p.h, err);
    if (!px) goto fail;
    size_t rawlen;
    const char *ierr;
    uint8_t *raw = inflate(z + 2, zlen - 2, &rawlen, &ierr);
    free(z);
    z = 0;
    if (!raw) {
        free(px);
        *err = "the PNG file's pixels are damaged";
        return -1;
    }
    // the passes: one, or Adam7's seven
    static const int xs[7] = {0, 4, 0, 2, 0, 1, 0}, ys[7] = {0, 0, 4, 0, 2, 0, 1};
    static const int dx[7] = {8, 8, 4, 4, 2, 2, 1}, dy[7] = {8, 8, 8, 4, 4, 2, 2};
    int bits = p.depth * p.channels, bpp = bits < 8 ? 1 : bits / 8;
    size_t at = 0;
    for (int pass = interlaced ? 0 : 6; pass < 7; pass++) {
        int x0 = interlaced ? xs[pass] : 0, y0 = interlaced ? ys[pass] : 0;
        int sx = interlaced ? dx[pass] : 1, sy = interlaced ? dy[pass] : 1;
        long pw = p.w > x0 ? (p.w - x0 + sx - 1) / sx : 0, ph = p.h > y0 ? (p.h - y0 + sy - 1) / sy : 0;
        if (!pw || !ph) continue;
        size_t rowlen = ((size_t)pw * bits + 7) / 8;
        const uint8_t *prev = 0;
        for (long r = 0; r < ph; r++) {
            if (rawlen - at < rowlen + 1) {
                free(raw);
                free(px);
                *err = "the PNG file's pixels are cut short";
                return -1;
            }
            uint8_t *row = raw + at + 1;
            if (unfilter(raw[at], row, prev, rowlen, bpp) < 0) {
                free(raw);
                free(px);
                *err = "the PNG file's pixels are damaged";
                return -1;
            }
            uint32_t *o = px + (y0 + r * sy) * p.w;
            for (long i = 0; i < pw; i++) o[x0 + i * sx] = png_pixel(&p, row, i);
            prev = row;
            at += rowlen + 1;
        }
    }
    free(raw);
    *out = (struct image){(int)p.w, (int)p.h, px};
    return 0;
fail:
    free(z);
    return -1;
}

// --- PPM and PGM ------------------------------------------------------------------------------------

// The next number of a PNM header or plain-text body; -1 if there is none.
static long pnm_number(const uint8_t *d, size_t n, size_t *pos) {
    size_t i = *pos;
    for (;;) {
        while (i < n && (d[i] == ' ' || d[i] == '\t' || d[i] == '\r' || d[i] == '\n')) i++;
        if (i < n && d[i] == '#') {
            while (i < n && d[i] != '\n') i++;
            continue;
        }
        break;
    }
    if (i >= n || d[i] < '0' || d[i] > '9') return -1;
    long v = 0;
    while (i < n && d[i] >= '0' && d[i] <= '9') {
        v = v * 10 + d[i++] - '0';
        if (v > 1000000) return -1;
    }
    *pos = i;
    return v;
}

static int pnm(const uint8_t *d, size_t n, struct image *out, const char **err) {
    char kind = d[1];
    bool color = kind == '6' || kind == '3', plain = kind == '3' || kind == '2';
    size_t pos = 2;
    long w = pnm_number(d, n, &pos), h = pnm_number(d, n, &pos), max = pnm_number(d, n, &pos);
    if (w < 0 || h < 0 || max < 1 || max > 65535) {
        *err = "bad PPM header";
        return -1;
    }
    pos++; // the one whitespace character before binary samples
    int ch = color ? 3 : 1, size = max > 255 ? 2 : 1;
    uint32_t *px = alloc_pixels(w, h, err);
    if (!px) return -1;
    if (!plain && (pos > n || (n - pos) / ch / size / w < (size_t)h)) {
        free(px);
        *err = "the PPM file is cut short";
        return -1;
    }
    for (long i = 0; i < w * h; i++) {
        unsigned v[3];
        for (int k = 0; k < ch; k++) {
            long s;
            if (plain) {
                s = pnm_number(d, n, &pos);
                if (s < 0) {
                    free(px);
                    *err = "the PPM file is cut short";
                    return -1;
                }
            } else {
                s = size == 2 ? d[pos] << 8 | d[pos + 1] : d[pos];
                pos += size;
            }
            v[k] = (unsigned)((s > max ? max : s) * 255 / max);
        }
        px[i] = color ? argb(255, v[0], v[1], v[2]) : argb(255, v[0], v[0], v[0]);
    }
    *out = (struct image){(int)w, (int)h, px};
    return 0;
}

// --- any of them ------------------------------------------------------------------------------------

int image_decode(const uint8_t *d, size_t n, struct image *out, const char **err) {
    static const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    *out = (struct image){0, 0, 0};
    if (n >= 8 && !memcmp(d, png_sig, 8)) return png(d, n, out, err);
    if (n >= 2 && d[0] == 'B' && d[1] == 'M') return bmp(d, n, out, err);
    if (n >= 2 && d[0] == 'P' && d[1] >= '2' && d[1] <= '6' && d[1] != '4') return pnm(d, n, out, err);
    *err = "not a BMP, PNG or PPM picture";
    return -1;
}

// --- placing and drawing ----------------------------------------------------------------------------

void image_place_rect(int iw, int ih, int sw, int sh, int fit, int *x, int *y, int *w, int *h) {
    long long W = iw, H = ih;
    switch (fit) {
    case IMAGE_FILL:
    case IMAGE_FIT: {
        // wider than the screen (in shape): FILL matches the heights, FIT the widths
        bool wider = (long long)iw * sh > (long long)sw * ih;
        if (wider == (fit == IMAGE_FILL)) W = (2LL * iw * sh + ih) / (2LL * ih), H = sh;
        else W = sw, H = (2LL * ih * sw + iw) / (2LL * iw);
        break;
    }
    case IMAGE_STRETCH: W = sw, H = sh; break;
    case IMAGE_TILE:
        *x = *y = 0, *w = iw, *h = ih;
        return;
    default: break; // IMAGE_CENTER
    }
    if (W < 1) W = 1;
    if (H < 1) H = 1;
    *w = (int)W, *h = (int)H;
    *x = (int)((sw - W) / 2), *y = (int)((sh - H) / 2);
}

// src over dst, keeping dst opaque
static uint32_t over(uint32_t dst, uint32_t src) {
    unsigned a = src >> 24;
    if (a == 255) return src;
    if (!a) return dst;
    uint32_t r = 0xFF000000;
    for (int s = 0; s < 24; s += 8) {
        int d = dst >> s & 0xFF, c = src >> s & 0xFF;
        r |= (uint32_t)(d + (c - d) * (int)a / 255) << s;
    }
    return r;
}

static uint32_t lerp(uint32_t a, uint32_t b, int f) { // f in 0..256
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        int x = a >> s & 0xFF, y = b >> s & 0xFF;
        r |= (uint32_t)(x + ((y - x) * f >> 8)) << s;
    }
    return r;
}

// For one axis: where each screen pixel of the picture's span samples it.
// Enlarging (or the same size): the two pixels around it and how far between
// (0..256); shrinking: the first pixel covered and one past the last.
struct axis {
    int a, b, f;
};

static struct axis *axis_map(int from, int to, int at, int screen, bool shrink) {
    struct axis *m = malloc(sizeof(struct axis) * (size_t)(screen > 0 ? screen : 1));
    if (!m) return 0;
    for (int i = 0; i < screen; i++) {
        long long t = i - at; // position within the picture's span
        if (shrink) {
            long long a = t * from / to, b = ((t + 1) * from + to - 1) / to;
            if (a < 0) a = 0;
            if (b <= a) b = a + 1;
            if (b > from) b = from, a = from - 1;
            m[i] = (struct axis){(int)a, (int)b, 0};
        } else {
            long long u = (2 * t + 1) * from * 256 / (2LL * to) - 128; // in 1/256 pixels
            if (u < 0) u = 0;
            if (u > (long long)(from - 1) * 256) u = (long long)(from - 1) * 256;
            int a = (int)(u >> 8);
            m[i] = (struct axis){a, a + 1 < from ? a + 1 : a, (int)(u & 255)};
        }
    }
    return m;
}

void image_draw(const struct image *img, uint32_t *dst, int sw, int sh, int stride, int fit) {
    if (!img->px || img->w <= 0 || img->h <= 0 || sw <= 0 || sh <= 0) return;
    if (fit == IMAGE_TILE) {
        for (int y = 0; y < sh; y++) {
            const uint32_t *s = img->px + (long)(y % img->h) * img->w;
            uint32_t *o = dst + (long)y * stride;
            for (int x = 0; x < sw; x++) o[x] = over(o[x], s[x % img->w]);
        }
        return;
    }
    int rx, ry, rw, rh;
    image_place_rect(img->w, img->h, sw, sh, fit, &rx, &ry, &rw, &rh);
    int x0 = rx > 0 ? rx : 0, x1 = rx + rw < sw ? rx + rw : sw;
    int y0 = ry > 0 ? ry : 0, y1 = ry + rh < sh ? ry + rh : sh;
    if (x0 >= x1 || y0 >= y1) return;
    bool shrink = rw < img->w || rh < img->h;
    struct axis *mx = axis_map(img->w, rw, rx, sw, shrink), *my = axis_map(img->h, rh, ry, sh, shrink);
    if (!mx || !my) {
        free(mx);
        free(my);
        return;
    }
    const uint32_t *px = img->px;
    long iw = img->w;
    for (int y = y0; y < y1; y++) {
        uint32_t *o = dst + (long)y * stride;
        struct axis ay = my[y];
        for (int x = x0; x < x1; x++) {
            struct axis ax = mx[x];
            uint32_t c;
            if (!shrink) {
                uint32_t top = lerp(px[ay.a * iw + ax.a], px[ay.a * iw + ax.b], ax.f);
                uint32_t bottom = lerp(px[ay.b * iw + ax.a], px[ay.b * iw + ax.b], ax.f);
                c = lerp(top, bottom, ay.f);
            } else { // the average of the pixels covered
                uint64_t sum[4] = {0, 0, 0, 0}, count = (uint64_t)(ay.b - ay.a) * (uint64_t)(ax.b - ax.a);
                for (int sy = ay.a; sy < ay.b; sy++)
                    for (int sx = ax.a; sx < ax.b; sx++) {
                        uint32_t v = px[sy * iw + sx];
                        sum[0] += v & 0xFF, sum[1] += v >> 8 & 0xFF, sum[2] += v >> 16 & 0xFF, sum[3] += v >> 24;
                    }
                c = 0;
                for (int k = 0; k < 4; k++) c |= (uint32_t)((sum[k] + count / 2) / count) << (8 * k);
            }
            o[x] = over(o[x], c);
        }
    }
    free(mx);
    free(my);
}
