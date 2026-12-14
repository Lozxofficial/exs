/* desktop/exsd/image.c: decoding BMP, PNG and PPM pictures, and placing one on the screen. */
#include <stdlib.h>
#include <string.h>
#include "check.h"
#include "exs.h"
#include "image_vectors.h"

TEST(image_decode_vectors, "LLR-DESK-IMG-001, LLR-DESK-IMG-002, LLR-DESK-IMG-003") {
    for (unsigned v = 0; v < sizeof IMAGE_VECTORS / sizeof IMAGE_VECTORS[0]; v++) {
        const struct image_vector *t = &IMAGE_VECTORS[v];
        struct image img;
        const char *err = 0;
        int r = image_decode(t->data, t->size, &img, &err);
        if (r) check_fail(__FILE__, __LINE__, "%s: %s", t->name, err ? err : "?");
        if (r) continue;
        if ((unsigned)(img.w * img.h) != t->npx) check_fail(__FILE__, __LINE__, "%s: %dx%d", t->name, img.w, img.h);
        for (unsigned i = 0; i < t->npx && (unsigned)(img.w * img.h) == t->npx; i++)
            if (img.px[i] != t->px[i]) {
                check_fail(__FILE__, __LINE__, "%s: pixel %u is %08x, not %08x", t->name, i, img.px[i], t->px[i]);
                break;
            }
        image_free(&img);
        CHECK(img.px == 0 && img.w == 0);
    }
}

/* Decoding fails with a reason, leaving no picture. */
static void refused(const unsigned char *d, size_t n, const char *why) {
    struct image img = {1, 1, (uint32_t *)1};
    const char *err = 0;
    CHECK_EQ(image_decode(d, n, &img, &err), -1);
    CHECK(img.px == 0);
    if (!err || !strstr(err, why)) check_fail(__FILE__, __LINE__, "\"%s\" doesn't say \"%s\"", err ? err : "", why);
}

TEST(image_decode_refuses, "LLR-DESK-IMG-001, LLR-DESK-IMG-002, LLR-DESK-IMG-003, LLR-DESK-IMG-004") {
    unsigned char buf[4096];
    refused((const unsigned char *)"GIF89a", 6, "not a BMP, PNG or PPM");
    refused((const unsigned char *)"", 0, "not a BMP");
    /* cut short, anywhere */
    refused(PNG_RGB8, 20, "cut short");
    refused(PNG_RGB8, sizeof PNG_RGB8 - 12, "cut short"); /* no IEND */
    refused(BMP_24, 40, "cut short");
    refused(BMP_24, sizeof BMP_24 - 1, "cut short");
    refused(PPM_P6, sizeof PPM_P6 - 1, "cut short");
    refused((const unsigned char *)"P3 2 1 255 1 2 3 4", 18, "cut short");
    refused((const unsigned char *)"P6 2 x 255\n", 11, "bad PPM header");
    refused((const unsigned char *)"P6 2 2 0\n", 9, "bad PPM header");
    /* too big: 8193 pixels wide */
    refused((const unsigned char *)"P5 8193 1 255\n", 14, "too big");
    refused((const unsigned char *)"P5 0 1 255\n", 11, "no pixels");
    /* PNG: a damaged zlib header, damaged pixels, an unknown critical chunk, a bad header */
    memcpy(buf, PNG_RGB8, sizeof PNG_RGB8);
    size_t idat = 8 + 25 + 12 + 12; /* signature, IHDR, tEXt "Comment\0test" (12 bytes of data) */
    CHECK(!memcmp(buf + idat + 4, "IDAT", 4));
    buf[idat + 8] = 0x79; /* method 9 */
    refused(buf, sizeof PNG_RGB8, "not compressed the usual way");
    memcpy(buf, PNG_RGB8, sizeof PNG_RGB8);
    buf[idat + 10] ^= 0xFF; /* the first DEFLATE block */
    buf[idat + 11] ^= 0xFF;
    {
        struct image img;
        const char *err;
        if (image_decode(buf, sizeof PNG_RGB8, &img, &err) == 0) image_free(&img); /* may decode to other pixels */
    }
    memcpy(buf, PNG_RGB8, sizeof PNG_RGB8);
    memcpy(buf + 8 + 25 + 4, "ZZZZ", 4); /* tEXt becomes a critical chunk nobody knows */
    refused(buf, sizeof PNG_RGB8, "unsupported PNG");
    memcpy(buf, PNG_RGB8, sizeof PNG_RGB8);
    buf[8 + 8 + 9] = 5; /* colour type 5 */
    refused(buf, sizeof PNG_RGB8, "unsupported PNG");
    memcpy(buf, PNG_RGB8, sizeof PNG_RGB8);
    buf[8 + 8 + 8] = 4; /* 4-bit colour */
    refused(buf, sizeof PNG_RGB8, "unsupported PNG");
    memcpy(buf, PNG_RGB8, sizeof PNG_RGB8);
    buf[8 + 8 + 7] = 50; /* taller than the pixels */
    refused(buf, sizeof PNG_RGB8, "cut short");
    memcpy(buf, PNG_RGB8, sizeof PNG_RGB8);
    memcpy(buf + 8 + 4, "IHDQ", 4); /* no IHDR first */
    refused(buf, sizeof PNG_RGB8, "bad PNG header");
    memcpy(buf, PNG_PAL4, sizeof PNG_PAL4);
    memcpy(buf + 8 + 25 + 4, "pLTE", 4); /* the palette left out (as an ancillary chunk) */
    refused(buf, sizeof PNG_PAL4, "no palette");
    /* BMP: RLE, an unknown header, a bad depth */
    memcpy(buf, BMP_8, sizeof BMP_8);
    buf[30] = 1;
    refused(buf, sizeof BMP_8, "RLE");
    buf[30] = 9;
    refused(buf, sizeof BMP_8, "compression");
    memcpy(buf, BMP_8, sizeof BMP_8);
    buf[14] = 20;
    refused(buf, sizeof BMP_8, "unknown kind of BMP");
    memcpy(buf, BMP_8, sizeof BMP_8);
    buf[28] = 7;
    refused(buf, sizeof BMP_8, "colour depth");
    memcpy(buf, BMP_24, sizeof BMP_24);
    buf[30] = 3; /* bit fields on 24 bits */
    refused(buf, sizeof BMP_24, "colour depth");
}

TEST(image_bmp_all_zero_alpha_is_opaque, "LLR-DESK-IMG-001") {
    unsigned char buf[256];
    memcpy(buf, BMP_32_V5, sizeof BMP_32_V5);
    unsigned off = buf[10] | buf[11] << 8;
    for (unsigned i = off + 3; i < sizeof BMP_32_V5; i += 4) buf[i] = 0;
    struct image img;
    const char *err;
    CHECK_EQ(image_decode(buf, sizeof BMP_32_V5, &img, &err), 0);
    CHECK_EQ(img.px[0] >> 24, 255);
    CHECK_EQ(img.px[7] >> 24, 255);
    image_free(&img);
}

TEST(image_place_rects, "LLR-DESK-IMG-005") {
    int x, y, w, h;
    /* a 200x100 picture on a 400x300 screen */
    image_place_rect(200, 100, 400, 300, IMAGE_FILL, &x, &y, &w, &h);
    CHECK(x == -100 && y == 0 && w == 600 && h == 300);
    image_place_rect(200, 100, 400, 300, IMAGE_FIT, &x, &y, &w, &h);
    CHECK(x == 0 && y == 50 && w == 400 && h == 200);
    image_place_rect(200, 100, 400, 300, IMAGE_STRETCH, &x, &y, &w, &h);
    CHECK(x == 0 && y == 0 && w == 400 && h == 300);
    image_place_rect(200, 100, 400, 300, IMAGE_CENTER, &x, &y, &w, &h);
    CHECK(x == 100 && y == 100 && w == 200 && h == 100);
    image_place_rect(200, 100, 400, 300, IMAGE_TILE, &x, &y, &w, &h);
    CHECK(x == 0 && y == 0 && w == 200 && h == 100);
    /* a tall one */
    image_place_rect(100, 400, 400, 300, IMAGE_FILL, &x, &y, &w, &h);
    CHECK(x == 0 && y == -650 && w == 400 && h == 1600);
    image_place_rect(100, 400, 400, 300, IMAGE_FIT, &x, &y, &w, &h);
    CHECK(x == 162 && y == 0 && w == 75 && h == 300);
    /* bigger than the screen at its own size: centred, sticking out */
    image_place_rect(1000, 500, 400, 300, IMAGE_CENTER, &x, &y, &w, &h);
    CHECK(x == -300 && y == -100 && w == 1000 && h == 500);
    /* never smaller than a pixel */
    image_place_rect(8000, 1, 100, 100, IMAGE_FIT, &x, &y, &w, &h);
    CHECK(w == 100 && h == 1 && y == 49);
}

static uint32_t screen[64 * 64];

static void clear(uint32_t c) {
    for (int i = 0; i < 64 * 64; i++) screen[i] = c;
}

TEST(image_draw_fits, "LLR-DESK-IMG-006") {
    uint32_t px[4] = {0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF};
    struct image img = {2, 2, px};
    /* stretched 2x2 -> 4x4 (stride 64): bilinear, the corners keep their colours */
    clear(0xFF000000);
    image_draw(&img, screen, 4, 4, 64, IMAGE_STRETCH);
    CHECK_EQ(screen[0], 0xFFFF0000);
    CHECK_EQ(screen[3], 0xFF00FF00);
    CHECK_EQ(screen[3 * 64], 0xFF0000FF);
    CHECK_EQ(screen[3 * 64 + 3], 0xFFFFFFFF);
    CHECK_EQ(screen[1], 0xFFBF3F00); /* a quarter of the way from red to green */
    CHECK_EQ(screen[4], 0xFF000000); /* past the screen's width: untouched */
    /* centred at its own size on 6x4: exact pixels, the rest left */
    clear(0xFF101010);
    image_draw(&img, screen, 6, 4, 64, IMAGE_CENTER);
    CHECK_EQ(screen[64 + 2], 0xFFFF0000);
    CHECK_EQ(screen[64 + 3], 0xFF00FF00);
    CHECK_EQ(screen[2 * 64 + 2], 0xFF0000FF);
    CHECK_EQ(screen[2 * 64 + 3], 0xFFFFFFFF);
    CHECK_EQ(screen[0], 0xFF101010);
    CHECK_EQ(screen[64 + 1], 0xFF101010);
    /* fit on 8x4: the middle 4x4, the sides left */
    clear(0xFF101010);
    image_draw(&img, screen, 8, 4, 64, IMAGE_FIT);
    CHECK_EQ(screen[1], 0xFF101010);
    CHECK_EQ(screen[2], 0xFFFF0000);
    CHECK_EQ(screen[3 * 64 + 5], 0xFFFFFFFF);
    CHECK_EQ(screen[6], 0xFF101010);
    /* fill on 8x4: 8x8, the middle rows shown */
    clear(0xFF101010);
    image_draw(&img, screen, 8, 4, 64, IMAGE_FILL);
    for (int i = 0; i < 8; i++) CHECK(screen[i] != 0xFF101010 && screen[3 * 64 + i] != 0xFF101010);
    /* tiled on 5x3 */
    clear(0);
    image_draw(&img, screen, 5, 3, 64, IMAGE_TILE);
    CHECK_EQ(screen[0], 0xFFFF0000);
    CHECK_EQ(screen[2], 0xFFFF0000);
    CHECK_EQ(screen[3], 0xFF00FF00);
    CHECK_EQ(screen[4], 0xFFFF0000);
    CHECK_EQ(screen[64 + 4], 0xFF0000FF);
    CHECK_EQ(screen[2 * 64 + 1], 0xFF00FF00);
    CHECK_EQ(screen[5], 0);
    /* nothing to draw */
    struct image none = {0, 0, 0};
    clear(7);
    image_draw(&none, screen, 4, 4, 64, IMAGE_FILL);
    image_draw(&img, screen, 0, 4, 64, IMAGE_FILL);
    CHECK_EQ(screen[0], 7);
}

TEST(image_draw_shrinks_and_blends, "LLR-DESK-IMG-006") {
    /* 4x2 shrunk to 2x1: each pixel the average of the 2x2 it covers */
    uint32_t px[8] = {0xFF000000, 0xFF646464, 0xFFFF0000, 0xFFFF0000,
                      0xFFC8C8C8, 0xFF000000, 0xFF0000FF, 0xFF0000FF};
    struct image img = {4, 2, px};
    clear(0);
    image_draw(&img, screen, 2, 1, 64, IMAGE_STRETCH);
    CHECK_EQ(screen[0], 0xFF4B4B4B); /* (0 + 100 + 200 + 0) / 4 = 75 */
    CHECK_EQ(screen[1], 0xFF800080); /* (255 + 255 + 0 + 0) / 4 = 127.5, rounded */
    /* transparency blends over the backdrop, which stays opaque */
    uint32_t t[2] = {0x00FFFFFF, 0x80FFFFFF};
    struct image tr = {2, 1, t};
    clear(0xFF000000);
    image_draw(&tr, screen, 2, 1, 64, IMAGE_CENTER);
    CHECK_EQ(screen[0], 0xFF000000);
    CHECK_EQ(screen[1], 0xFF808080);
    clear(0xFF000000);
    image_draw(&tr, screen, 4, 1, 64, IMAGE_TILE);
    CHECK_EQ(screen[2], 0xFF000000);
    CHECK_EQ(screen[3], 0xFF808080);
}
