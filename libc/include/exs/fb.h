// /dev/fb0: the screen. Opening it hides the text console until closed.
#pragma once
#include <stdint.h>
#define EXS_FB_GET_INFO 0x4600
struct exs_fb_info {
    uint32_t width, height, pitch, bpp;
    uint8_t red_shift, green_shift, blue_shift, _pad;
    uint32_t _pad2;
    uint64_t size; // bytes to mmap
};
