// Text console drawn onto the linear framebuffer with an 8x16 font.
//
// A shadow grid of characters is kept so scrolling redraws from memory rather
// than reading the framebuffer back (reads from video memory are very slow on
// real hardware).
#include "kernel.h"
#include "console.h"

#define CW 8
#define CH 16
#define MAX_COLS 256
#define MAX_ROWS 128

extern const uint8_t font8x16[128][16];

struct cell {
    char ch;
    uint32_t fg, bg;
};

static struct framebuffer fb;
static int ready;
static int cols, rows, cx, cy;
static uint32_t fg, bg; // already in framebuffer pixel format
static struct cell grid[MAX_ROWS][MAX_COLS];

static uint32_t pack(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return (r << fb.red_shift) | (g << fb.green_shift) | (b << fb.blue_shift);
}

static void draw_cell(int col, int row, int cursor) {
    struct cell *c = &grid[row][col];
    uint8_t ch = (uint8_t)c->ch < 128 ? (uint8_t)c->ch : '?';
    const uint8_t *glyph = font8x16[ch];
    uint8_t *line = (uint8_t *)fb.virt + (uint64_t)row * CH * fb.pitch + (uint64_t)col * CW * 4;
    for (int y = 0; y < CH; y++, line += fb.pitch) {
        uint32_t *px = (uint32_t *)line;
        uint8_t bits = glyph[y];
        if (cursor && y >= CH - 2) bits = 0xFF;
        for (int x = 0; x < CW; x++) px[x] = (bits & (0x80 >> x)) ? c->fg : c->bg;
    }
}

static void redraw_all(void) {
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) draw_cell(c, r, 0);
}

void fbcon_set_color(uint32_t fg_rgb, uint32_t bg_rgb) {
    fg = pack(fg_rgb);
    bg = pack(bg_rgb);
}

void fbcon_clear(void) {
    if (!ready) return;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) grid[r][c] = (struct cell){' ', fg, bg};
    // also clear the strip right/below the grid
    for (uint32_t y = 0; y < fb.height; y++) {
        uint32_t *px = (uint32_t *)((uint8_t *)fb.virt + (uint64_t)y * fb.pitch);
        for (uint32_t x = 0; x < fb.width; x++) px[x] = bg;
    }
    cx = cy = 0;
    draw_cell(cx, cy, 1);
}

void fbcon_init(const struct framebuffer *info) {
    fb = *info;
    cols = fb.width / CW;
    rows = fb.height / CH;
    if (cols > MAX_COLS) cols = MAX_COLS;
    if (rows > MAX_ROWS) rows = MAX_ROWS;
    ready = 1;
    fbcon_set_color(0xD0D0D0, 0x101418);
    fbcon_clear();
}

static void scroll(void) {
    memmove(grid[0], grid[1], sizeof(grid[0]) * (rows - 1));
    for (int c = 0; c < cols; c++) grid[rows - 1][c] = (struct cell){' ', fg, bg};
    redraw_all();
}

void fbcon_putc(char ch) {
    if (!ready) return;
    draw_cell(cx, cy, 0); // erase cursor
    switch (ch) {
    case '\n':
        cx = 0;
        cy++;
        break;
    case '\r':
        cx = 0;
        break;
    case '\b':
        if (cx > 0) cx--;
        break;
    case '\t':
        cx = (cx + 8) & ~7;
        break;
    default:
        grid[cy][cx] = (struct cell){ch, fg, bg};
        draw_cell(cx, cy, 0);
        cx++;
    }
    if (cx >= cols) {
        cx = 0;
        cy++;
    }
    if (cy >= rows) {
        scroll();
        cy = rows - 1;
    }
    draw_cell(cx, cy, 1);
}

void console_write(const char *s, uint64_t len) {
    for (uint64_t i = 0; i < len; i++) {
        serial_putc(s[i]);
        fbcon_putc(s[i]);
    }
}
