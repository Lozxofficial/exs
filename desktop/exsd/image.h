// Pictures for the wallpaper: decoding BMP, PNG and PPM files into pixels,
// and placing a picture on the screen (fill, fit, stretch, center, tile).
// Pure functions of their arguments, so the host unit tests can check them
// (tests/unit/test_image.c); reading a file is in image_file.c.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define IMAGE_MAX_SIDE 8192          // wider or taller pictures are refused
#define IMAGE_MAX_FILE (64u << 20)   // and so are files bigger than this

// A decoded picture: w x h pixels, 0xAARRGGBB, row by row from the top, the
// colour not multiplied by alpha.
struct image {
    int w, h;
    uint32_t *px;
};

// How a picture covers the screen.
enum {
    IMAGE_FILL,    // scaled to cover the whole screen, keeping its shape; what sticks out is cut off
    IMAGE_FIT,     // scaled to fit inside the screen, keeping its shape; the rest shows the backdrop
    IMAGE_STRETCH, // scaled to the screen's width and height
    IMAGE_CENTER,  // at its own size, in the middle
    IMAGE_TILE,    // at its own size, repeated from the top left
    IMAGE_FIT_COUNT
};

// Decodes a BMP (1, 4, 8, 16, 24 or 32 bits a pixel, uncompressed or with
// bit fields; bottom-up or top-down), PNG (every colour type and bit depth,
// interlaced or not, with tRNS transparency) or PPM/PGM (P6, P5, P3, P2;
// up to 16 bits a sample) picture from n bytes at data. Returns 0 and the
// picture in *out (free it with image_free), or -1 with why in *err.
int image_decode(const uint8_t *data, size_t n, struct image *out, const char **err);
void image_free(struct image *img);

// Where a picture of iw x ih pixels goes on a screen of sw x sh for a fit
// (IMAGE_*): the rectangle (x, y, w, h) it is drawn into, which may stick
// out of the screen. For IMAGE_TILE it is the first tile, at 0, 0.
void image_place_rect(int iw, int ih, int sw, int sh, int fit, int *x, int *y, int *w, int *h);

// Draws img onto the sw x sh pixels at dst (stride pixels a row) as fit
// (IMAGE_*) says, blended over what is there where it is transparent:
// smoothly scaled (bilinear when enlarged, the average of the pixels
// covered when shrunk).
void image_draw(const struct image *img, uint32_t *dst, int sw, int sh, int stride, int fit);


// image_file.c: reads and decodes the picture file at path (image_decode).
int image_load(const char *path, struct image *out, const char **err);
