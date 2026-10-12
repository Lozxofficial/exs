#pragma once
#include <stdint.h>
struct winsize {
    uint16_t ws_row, ws_col, ws_xpixel, ws_ypixel;
};
#define TCGETS 0x5401
#define TCSETS 0x5402
#define TIOCGPGRP 0x540F
#define TIOCGWINSZ 0x5413
int ioctl(int fd, unsigned long req, ...);
