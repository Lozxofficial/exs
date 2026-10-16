// Text console drawn onto the linear framebuffer with an 8x16 font.
//
// A shadow grid of characters is kept so scrolling redraws from memory rather
// than reading the framebuffer back (reads from video memory are very slow on
// real hardware).
#include "kernel.h"
#include "dev/console.h"
#include "lib/spinlock.h"

#define CW 8
#define CH 16
#define MAX_COLS 256
#define MAX_ROWS 128

#define DEFAULT_FG 0xD0D0D0
#define DEFAULT_BG 0x101418

extern const uint8_t font8x16[128][16];

struct cell {
    char ch;
    uint32_t fg, bg;
};

static struct framebuffer fb;
static int ready;
static int hidden; // a program owns the screen (/dev/fb0); keep the grid only
static int cols, rows, cx, cy;
static uint32_t fg, bg; // already in framebuffer pixel format
static struct cell grid[MAX_ROWS][MAX_COLS];

static uint32_t pack(uint32_t rgb) {
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return (r << fb.red_shift) | (g << fb.green_shift) | (b << fb.blue_shift);
}

static void draw_cell(int col, int row, int cursor) {
    if (hidden || row < 0 || row >= rows || col < 0 || col >= cols) return;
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
    for (uint32_t y = 0; y < fb.height && !hidden; y++) {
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
    fbcon_set_color(DEFAULT_FG, DEFAULT_BG);
    fbcon_clear();
}

// Switch to a new virtual address for the same framebuffer (the kernel maps
// it write-combining once its own page tables are up).
void fbcon_remap(void *virt) {
    fb.virt = (uint64_t)virt;
    redraw_all();
}

static void scroll(void) {
    memmove(grid[0], grid[1], sizeof(grid[0]) * (rows - 1));
    for (int c = 0; c < cols; c++) grid[rows - 1][c] = (struct cell){' ', fg, bg};
    redraw_all();
}

const struct framebuffer *fbcon_info(void) { return ready ? &fb : 0; }

// Set while the console is being drawn; console output and the repaint below
// run with interrupts off so writers never see a half-updated cursor.
static int drawing;

void fbcon_hide(int hide) {
    if (!ready || hide == hidden) return;
    uint64_t fl = irq_save();
    drawing = 1;
    hidden = hide;
    if (hidden) {
        drawing = 0;
        irq_restore(fl);
        return;
    }
    for (uint32_t y = 0; y < fb.height; y++) { // repaint everything the owner drew over
        uint32_t *px = (uint32_t *)((uint8_t *)fb.virt + (uint64_t)y * fb.pitch);
        for (uint32_t x = 0; x < fb.width; x++) px[x] = bg;
    }
    redraw_all();
    draw_cell(cx, cy, 1);
    drawing = 0;
    irq_restore(fl);
}

int fbcon_cols(void) { return cols; }
int fbcon_rows(void) { return rows; }

// --- a small subset of ANSI escape sequences: colours (m), clear (J), cursor
// position (H) and erase to end of line (K)

static const uint32_t palette[16] = {
    0x101418, 0xD04040, 0x40B040, 0xC0A030, 0x4070D0, 0xB050C0, 0x30A0B0, 0xD0D0D0,
    0x606870, 0xFF6060, 0x60E060, 0xFFE060, 0x6CC3FF, 0xF080FF, 0x60E0F0, 0xFFFFFF,
};

static int esc_state, esc_params[8], esc_nparams;
static uint32_t cur_fg_rgb = DEFAULT_FG, cur_bg_rgb = DEFAULT_BG;
static int bold;

static void apply_sgr(void) {
    if (esc_nparams == 0) esc_params[esc_nparams++] = 0;
    for (int i = 0; i < esc_nparams; i++) {
        int p = esc_params[i];
        if (p == 0) cur_fg_rgb = DEFAULT_FG, cur_bg_rgb = DEFAULT_BG, bold = 0;
        else if (p == 1) bold = 1;
        else if (p == 22) bold = 0;
        else if (p >= 30 && p <= 37) cur_fg_rgb = palette[p - 30 + (bold ? 8 : 0)];
        else if (p == 39) cur_fg_rgb = DEFAULT_FG;
        else if (p >= 40 && p <= 47) cur_bg_rgb = palette[p - 40];
        else if (p == 49) cur_bg_rgb = DEFAULT_BG;
        else if (p >= 90 && p <= 97) cur_fg_rgb = palette[p - 90 + 8];
    }
    fbcon_set_color(cur_fg_rgb, cur_bg_rgb);
}

static void handle_escape(char final) {
    int n = esc_params[0] > 0 ? esc_params[0] : 1; // count for cursor movement
    switch (final) {
    case 'm':
        apply_sgr();
        break;
    case 'J':
        if (esc_params[0] == 2) {
            fbcon_clear();
        } else if (esc_params[0] == 0) { // cursor to end of screen
            for (int y = cy; y < rows; y++)
                for (int c = y == cy ? cx : 0; c < cols; c++) {
                    grid[y][c] = (struct cell){' ', fg, bg};
                    draw_cell(c, y, 0);
                }
        }
        break;
    case 'A': // cursor up, down, forward, back, to column
        cy -= n < cy ? n : cy;
        break;
    case 'B':
        cy = cy + n < rows ? cy + n : rows - 1;
        break;
    case 'C':
        cx = cx + n < cols ? cx + n : cols - 1;
        break;
    case 'D':
        cx -= n < cx ? n : cx;
        break;
    case 'G':
        cx = n - 1 < cols ? n - 1 : cols - 1;
        break;
    case 'H':
        cy = esc_nparams > 0 && esc_params[0] > 0 ? esc_params[0] - 1 : 0;
        cx = esc_nparams > 1 && esc_params[1] > 0 ? esc_params[1] - 1 : 0;
        if (cy >= rows) cy = rows - 1;
        if (cx >= cols) cx = cols - 1;
        break;
    case 'K':
        for (int c = cx; c < cols; c++) {
            grid[cy][c] = (struct cell){' ', fg, bg};
            draw_cell(c, cy, 0);
        }
        break;
    }
}

// Returns true if ch was consumed by an escape sequence.
static bool escape_putc(char ch) {
    if (esc_state == 0) {
        if (ch != 0x1B) return false;
        esc_state = 1;
        return true;
    }
    if (esc_state == 1) {
        esc_state = ch == '[' ? 2 : 0;
        esc_nparams = 0;
        memset(esc_params, 0, sizeof(esc_params));
        return true;
    }
    if (ch >= '0' && ch <= '9') {
        if (esc_nparams == 0) esc_nparams = 1;
        esc_params[esc_nparams - 1] = esc_params[esc_nparams - 1] * 10 + (ch - '0');
    } else if (ch == ';') {
        if (esc_nparams == 0) esc_nparams = 1;
        if (esc_nparams < 8) esc_nparams++;
    } else if (ch == '?') {
        // private modes (e.g. cursor show/hide) are ignored
    } else {
        esc_state = 0;
        handle_escape(ch);
    }
    return true;
}

void fbcon_putc(char ch) {
    if (!ready) return;
    draw_cell(cx, cy, 0); // erase cursor
    if (escape_putc(ch)) {
        draw_cell(cx, cy, 1);
        return;
    }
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

// Writes to every console. A fault while drawing (whose report comes back
// here) goes to the serial port only, instead of faulting again in the
// framebuffer console.
void console_write(const char *s, uint64_t len) {
    for (uint64_t i = 0; i < len; i++) {
        uint64_t fl = irq_save(); // one character at a time keeps interrupt latency low
        serial_putc(s[i]);
        if (!drawing) {
            drawing = 1;
            fbcon_putc(s[i]);
            drawing = 0;
        }
        irq_restore(fl);
    }
}
