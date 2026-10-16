// Terminal: a terminal emulator running the shell on a pseudo-terminal.
//
// Understands the VT100/xterm sequences the exs shell and programs use:
// cursor movement, erasing, scrolling regions, insert/delete, 16, 256 and
// 24-bit colours, bold/underline/reverse, the alternate screen and the
// window title. Scrollback with the wheel or Shift+PageUp/PageDown;
// selecting text copies it, Ctrl+Shift+V or the middle button pastes.
#include <exs/input.h>
#include <exs_wire.h>
#include <exsui.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CELL_W 8
#define CELL_H 17
#define PAD 6
#define SCROLLBACK 1000
#define DEFAULT_COLOR 0x01000000u

#define A_BOLD 1
#define A_UNDERLINE 2
#define A_REVERSE 4

struct cell {
    uint32_t ch;
    uint32_t fg, bg; // 0xRRGGBB or DEFAULT_COLOR
    uint8_t attr;
};

struct line {
    struct cell *cells;
    int n;
};

static int cols, rows;
static struct cell *screen, *alt_screen; // rows * cols
static bool using_alt;
static struct line history[SCROLLBACK];
static int hist_n, hist_head; // ring buffer of lines that scrolled off the top
static int view;              // lines scrolled back, 0 = live
static int cx, cy, saved_cx, saved_cy;
static bool wrap_pending, cursor_visible = true, focused = true;
static int top, bottom; // scrolling region, inclusive
static uint32_t cur_fg = DEFAULT_COLOR, cur_bg = DEFAULT_COLOR;
static uint8_t cur_attr;
static int master = -1;
static pid_t child;
static ui_window *win;
static ui_widget *canvas;

// selection, in absolute line numbers (history lines first, then the screen)
static bool selecting, have_sel;
static int sel_a_line, sel_a_col, sel_b_line, sel_b_col;

static const uint32_t palette16[16] = {
    0x2E3440, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xD8DEE9,
    0x5C6370, 0xFF7B86, 0xB5E890, 0xFFD787, 0x7CC4FF, 0xE09EFF, 0x7FDBE6, 0xFFFFFF,
};
#define BG 0x1B1F27
#define FG 0xD8DEE9

static uint32_t color256(int n) {
    if (n < 16) return palette16[n];
    if (n < 232) {
        n -= 16;
        static const int lv[6] = {0, 95, 135, 175, 215, 255};
        return (lv[n / 36] << 16) | (lv[n / 6 % 6] << 8) | lv[n % 6];
    }
    int g = 8 + (n - 232) * 10;
    return (g << 16) | (g << 8) | g;
}

static struct cell blank(void) { return (struct cell){' ', cur_fg, cur_bg, 0}; }

static struct cell *at(int x, int y) { return &screen[y * cols + x]; }

static void clear_cells(int y, int x0, int x1) {
    for (int x = x0; x < x1 && x < cols; x++) *at(x, y) = blank();
}

static void push_history(int y) {
    if (using_alt) return;
    struct line *l = &history[(hist_head + hist_n) % SCROLLBACK];
    if (hist_n == SCROLLBACK) { // full: reuse the oldest
        l = &history[hist_head];
        hist_head = (hist_head + 1) % SCROLLBACK;
        hist_n--;
    }
    free(l->cells);
    l->cells = malloc(cols * sizeof(struct cell));
    memcpy(l->cells, at(0, y), cols * sizeof(struct cell));
    l->n = cols;
    hist_n++;
}

static void scroll_up(int n) {
    for (int k = 0; k < n; k++) {
        if (top == 0) push_history(0);
        memmove(at(0, top), at(0, top + 1), (bottom - top) * cols * sizeof(struct cell));
        clear_cells(bottom, 0, cols);
    }
}

static void scroll_down(int n) {
    for (int k = 0; k < n; k++) {
        memmove(at(0, top + 1), at(0, top), (bottom - top) * cols * sizeof(struct cell));
        clear_cells(top, 0, cols);
    }
}

static void newline(void) {
    if (cy == bottom) scroll_up(1);
    else if (cy < rows - 1) cy++;
}

static void put_char(uint32_t ch) {
    if (wrap_pending) {
        cx = 0;
        newline();
        wrap_pending = false;
    }
    struct cell *c = at(cx, cy);
    *c = (struct cell){ch, cur_fg, cur_bg, cur_attr};
    if (cx == cols - 1) wrap_pending = true;
    else cx++;
}

static void clamp_cursor(void) {
    if (cx < 0) cx = 0;
    if (cx >= cols) cx = cols - 1;
    if (cy < 0) cy = 0;
    if (cy >= rows) cy = rows - 1;
    wrap_pending = false;
}

static void reset_attrs(void) {
    cur_fg = cur_bg = DEFAULT_COLOR;
    cur_attr = 0;
}

static void sgr(int *p, int n) {
    if (n == 0) {
        reset_attrs();
        return;
    }
    for (int i = 0; i < n; i++) {
        int v = p[i];
        if (v == 0) reset_attrs();
        else if (v == 1) cur_attr |= A_BOLD;
        else if (v == 22) cur_attr &= ~A_BOLD;
        else if (v == 4) cur_attr |= A_UNDERLINE;
        else if (v == 24) cur_attr &= ~A_UNDERLINE;
        else if (v == 7) cur_attr |= A_REVERSE;
        else if (v == 27) cur_attr &= ~A_REVERSE;
        else if (v >= 30 && v <= 37) cur_fg = palette16[v - 30];
        else if (v >= 90 && v <= 97) cur_fg = palette16[v - 90 + 8];
        else if (v == 39) cur_fg = DEFAULT_COLOR;
        else if (v >= 40 && v <= 47) cur_bg = palette16[v - 40];
        else if (v >= 100 && v <= 107) cur_bg = palette16[v - 100 + 8];
        else if (v == 49) cur_bg = DEFAULT_COLOR;
        else if ((v == 38 || v == 48) && i + 1 < n) {
            uint32_t c = DEFAULT_COLOR;
            if (p[i + 1] == 5 && i + 2 < n) c = color256(p[i + 2] & 255), i += 2;
            else if (p[i + 1] == 2 && i + 4 < n) c = (p[i + 2] & 255) << 16 | (p[i + 3] & 255) << 8 | (p[i + 4] & 255), i += 4;
            if (v == 38) cur_fg = c;
            else cur_bg = c;
        }
    }
}

static void set_alt(bool on) {
    if (on == using_alt) return;
    struct cell *t = screen;
    screen = alt_screen;
    alt_screen = t;
    using_alt = on;
    if (on)
        for (int y = 0; y < rows; y++) clear_cells(y, 0, cols);
}

// --- the escape sequence parser -------------------------------------------------------

enum { S_TEXT, S_ESC, S_CSI, S_OSC, S_OSC_ESC, S_CHARSET };
static int state;
static int params[16], nparams;
static bool private_mode;
static char osc[256];
static int osc_len;
static uint32_t utf8_acc;
static int utf8_left;

static void csi(char final) {
    int p0 = nparams > 0 ? params[0] : 0, p1 = nparams > 1 ? params[1] : 0;
    int n = p0 ? p0 : 1;
    if (private_mode) {
        if (final == 'h' || final == 'l') {
            bool on = final == 'h';
            for (int i = 0; i < nparams; i++) {
                if (params[i] == 25) cursor_visible = on;
                if (params[i] == 1049 || params[i] == 47 || params[i] == 1047) {
                    if (on) saved_cx = cx, saved_cy = cy;
                    set_alt(on);
                    if (!on) cx = saved_cx, cy = saved_cy;
                }
            }
        }
        return;
    }
    switch (final) {
    case 'A': cy -= n; if (cy < top && cy + n >= top) cy = top; break;
    case 'B': cy += n; if (cy > bottom && cy - n <= bottom) cy = bottom; break;
    case 'C': cx += n; break;
    case 'D': cx -= n; break;
    case 'E': cx = 0, cy += n; break;
    case 'F': cx = 0, cy -= n; break;
    case 'G': cx = n - 1; break;
    case 'd': cy = n - 1; break;
    case 'H':
    case 'f': cy = (p0 ? p0 : 1) - 1, cx = (p1 ? p1 : 1) - 1; break;
    case 'J':
        if (p0 == 0) {
            clear_cells(cy, cx, cols);
            for (int y = cy + 1; y < rows; y++) clear_cells(y, 0, cols);
        } else if (p0 == 1) {
            for (int y = 0; y < cy; y++) clear_cells(y, 0, cols);
            clear_cells(cy, 0, cx + 1);
        } else {
            for (int y = 0; y < rows; y++) clear_cells(y, 0, cols);
        }
        break;
    case 'K':
        if (p0 == 0) clear_cells(cy, cx, cols);
        else if (p0 == 1) clear_cells(cy, 0, cx + 1);
        else clear_cells(cy, 0, cols);
        break;
    case 'L':
    case 'M':
        if (cy >= top && cy <= bottom) {
            int saved = top;
            top = cy;
            if (final == 'L') scroll_down(n > bottom - cy + 1 ? bottom - cy + 1 : n);
            else {
                for (int k = 0; k < n && k <= bottom - cy; k++) {
                    memmove(at(0, top), at(0, top + 1), (bottom - top) * cols * sizeof(struct cell));
                    clear_cells(bottom, 0, cols);
                }
            }
            top = saved;
        }
        break;
    case 'P':
        if (n > cols - cx) n = cols - cx;
        memmove(at(cx, cy), at(cx + n, cy), (cols - cx - n) * sizeof(struct cell));
        clear_cells(cy, cols - n, cols);
        break;
    case '@':
        if (n > cols - cx) n = cols - cx;
        memmove(at(cx + n, cy), at(cx, cy), (cols - cx - n) * sizeof(struct cell));
        clear_cells(cy, cx, cx + n);
        break;
    case 'X': clear_cells(cy, cx, cx + n); break;
    case 'S': scroll_up(n); break;
    case 'T': scroll_down(n); break;
    case 'm': sgr(params, nparams); break;
    case 'r':
        top = (p0 ? p0 : 1) - 1;
        bottom = (p1 ? p1 : rows) - 1;
        if (top < 0 || bottom >= rows || top >= bottom) top = 0, bottom = rows - 1;
        cx = cy = 0;
        break;
    case 's': saved_cx = cx, saved_cy = cy; break;
    case 'u': cx = saved_cx, cy = saved_cy; break;
    case 'n':
        if (p0 == 6) { // cursor position report
            char r[32];
            int len = snprintf(r, sizeof(r), "\033[%d;%dR", cy + 1, cx + 1);
            write(master, r, len);
        }
        break;
    }
    clamp_cursor();
}

static void feed(unsigned char c) {
    switch (state) {
    case S_TEXT:
        if (utf8_left) {
            if ((c & 0xC0) == 0x80) {
                utf8_acc = (utf8_acc << 6) | (c & 0x3F);
                if (--utf8_left == 0) put_char(utf8_acc);
                return;
            }
            utf8_left = 0;
        }
        if (c >= 0xC0) {
            utf8_left = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            utf8_acc = c & (0x3F >> utf8_left);
            return;
        }
        switch (c) {
        case 0x1B: state = S_ESC; return;
        case '\r': cx = 0, wrap_pending = false; return;
        case '\n':
        case 0x0B:
        case 0x0C: newline(); wrap_pending = false; return;
        case '\b': if (cx > 0) cx--; wrap_pending = false; return;
        case '\t': cx = (cx + 8) & ~7; if (cx >= cols) cx = cols - 1; return;
        case 0x07: return;
        }
        if (c >= 0x20 && c < 0x7F) put_char(c);
        return;
    case S_ESC:
        state = S_TEXT;
        switch (c) {
        case '[':
            state = S_CSI;
            nparams = 0;
            params[0] = 0;
            private_mode = false;
            return;
        case ']': state = S_OSC, osc_len = 0; return;
        case '(':
        case ')': state = S_CHARSET; return;
        case '7': saved_cx = cx, saved_cy = cy; return;
        case '8': cx = saved_cx, cy = saved_cy; return;
        case 'D': newline(); return;
        case 'E': cx = 0, newline(); return;
        case 'M':
            if (cy == top) scroll_down(1);
            else if (cy > 0) cy--;
            return;
        case 'c':
            reset_attrs();
            top = 0, bottom = rows - 1;
            for (int y = 0; y < rows; y++) clear_cells(y, 0, cols);
            cx = cy = 0;
            return;
        }
        return;
    case S_CHARSET: state = S_TEXT; return;
    case S_CSI:
        if (c == '?' || c == '>' || c == '=') {
            private_mode = true;
            return;
        }
        if (c >= '0' && c <= '9') {
            if (nparams == 0) nparams = 1;
            params[nparams - 1] = params[nparams - 1] * 10 + (c - '0');
            return;
        }
        if (c == ';' || c == ':') {
            if (nparams == 0) nparams = 1;
            if (nparams < 16) params[nparams++] = 0;
            return;
        }
        if (c >= 0x40 && c <= 0x7E) {
            state = S_TEXT;
            csi(c);
        }
        return;
    case S_OSC:
        if (c == 0x07 || c == 0x1B) {
            osc[osc_len] = 0;
            if ((osc[0] == '0' || osc[0] == '2') && osc[1] == ';') ui_window_set_title(win, osc + 2);
            state = c == 0x1B ? S_OSC_ESC : S_TEXT;
            return;
        }
        if (osc_len < (int)sizeof(osc) - 1) osc[osc_len++] = c;
        return;
    case S_OSC_ESC: state = S_TEXT; return; // the '\' of ESC \ (string terminator)
    }
}

// --- size -------------------------------------------------------------------------------

static void resize(int ncols, int nrows) {
    if (ncols < 10) ncols = 10;
    if (nrows < 3) nrows = 3;
    if (ncols == cols && nrows == rows) return;
    struct cell *ns = malloc(ncols * nrows * sizeof(struct cell)), *na = malloc(ncols * nrows * sizeof(struct cell));
    struct cell b = {' ', DEFAULT_COLOR, DEFAULT_COLOR, 0};
    for (int i = 0; i < ncols * nrows; i++) ns[i] = na[i] = b;
    // keep the bottom of the old screen (where the cursor usually is)
    int shift = cy - (nrows - 1);
    if (shift < 0) shift = 0;
    for (int y = 0; y < nrows && screen; y++) {
        int sy = y + shift;
        if (sy >= rows) break;
        for (int x = 0; x < ncols && x < cols; x++) ns[y * ncols + x] = screen[sy * cols + x];
    }
    if (screen && !using_alt)
        for (int y = 0; y < shift; y++) push_history(y);
    free(screen);
    free(alt_screen);
    screen = ns;
    alt_screen = na;
    cols = ncols;
    rows = nrows;
    cy -= shift;
    top = 0;
    bottom = rows - 1;
    clamp_cursor();
    if (master >= 0) {
        struct winsize ws = {rows, cols, 0, 0};
        ioctl(master, TIOCSWINSZ, &ws);
    }
}

// --- drawing ----------------------------------------------------------------------------

static struct cell *line_cells(int abs_line, int *n) {
    if (abs_line < hist_n) {
        struct line *l = &history[(hist_head + abs_line) % SCROLLBACK];
        *n = l->n;
        return l->cells;
    }
    *n = cols;
    return at(0, abs_line - hist_n);
}

static bool in_selection(int line, int col) {
    if (!have_sel) return false;
    int al = sel_a_line, ac = sel_a_col, bl = sel_b_line, bc = sel_b_col;
    if (al > bl || (al == bl && ac > bc)) {
        int t = al; al = bl; bl = t;
        t = ac; ac = bc; bc = t;
    }
    if (line < al || line > bl) return false;
    if (line == al && col < ac) return false;
    if (line == bl && col >= bc) return false;
    return true;
}

static void draw(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    resize((width - 2 * PAD) / CELL_W, (height - 2 * PAD) / CELL_H);
    gfx_fill(g, 0, 0, width, height, HEX(BG));
    int first = hist_n - view; // absolute line shown at the top
    for (int y = 0; y < rows; y++) {
        int n;
        struct cell *line = line_cells(first + y, &n);
        int py = PAD + y * CELL_H;
        for (int x = 0; x < cols && x < n; x++) {
            struct cell *c = &line[x];
            uint32_t fg = c->fg == DEFAULT_COLOR ? FG : c->fg, bg = c->bg == DEFAULT_COLOR ? BG : c->bg;
            if (c->attr & A_BOLD && c->fg != DEFAULT_COLOR)
                for (int k = 0; k < 8; k++) if (fg == palette16[k]) fg = palette16[k + 8];
            if (c->attr & A_REVERSE) {
                uint32_t t = fg; fg = bg; bg = t;
            }
            if (in_selection(first + y, x)) bg = 0x3E4A63, fg = 0xFFFFFF;
            bool cursor_here = view == 0 && x == cx && y == cy && cursor_visible;
            if (cursor_here && focused) {
                bg = 0xD8DEE9;
                fg = BG;
            }
            int px = PAD + x * CELL_W;
            if (bg != BG) gfx_fill(g, px, py, CELL_W, CELL_H, HEX(bg));
            if (cursor_here && !focused) gfx_outline(g, px, py, CELL_W, CELL_H, HEX(0xD8DEE9));
            if (c->ch != ' ')
                gfx_char(g, px, py + ui_font_mono.ascent, c->attr & A_BOLD ? &ui_font_mono_bold : &ui_font_mono, c->ch,
                         HEX(fg));
            if (c->attr & A_UNDERLINE) gfx_hline(g, px, py + CELL_H - 2, CELL_W, HEX(fg));
        }
    }
    if (view) { // a small marker while looking at the scrollback
        char buf[32];
        snprintf(buf, sizeof(buf), "%d lines up", view);
        int tw = gfx_text_width(&ui_font_small, buf);
        gfx_round_fill(g, width - tw - 22, 8, tw + 14, 20, 6, RGBA(255, 255, 255, 40));
        gfx_text(g, width - tw - 15, 22, &ui_font_small, buf, HEX(0xFFFFFF));
    }
}

// --- input ------------------------------------------------------------------------------

static void send_str(const char *s) {
    if (master >= 0) write(master, s, strlen(s));
}

static void copy_selection(void) {
    if (!have_sel) return;
    int al = sel_a_line, ac = sel_a_col, bl = sel_b_line, bc = sel_b_col;
    if (al > bl || (al == bl && ac > bc)) {
        int t = al; al = bl; bl = t;
        t = ac; ac = bc; bc = t;
    }
    size_t cap = (bl - al + 1) * (cols * 4 + 1) + 1, len = 0;
    char *out = malloc(cap);
    for (int l = al; l <= bl; l++) {
        int n;
        struct cell *line = line_cells(l, &n);
        int c0 = l == al ? ac : 0, c1 = l == bl ? bc : n;
        size_t start = len;
        for (int c = c0; c < c1 && c < n; c++) len += utf8_encode(line[c].ch, out + len);
        while (len > start && out[len - 1] == ' ') len--; // trailing blanks
        if (l != bl) out[len++] = '\n';
    }
    out[len] = 0;
    if (len) ui_clipboard_set(out);
    free(out);
}

static void paste(void) {
    char *t = ui_clipboard_get();
    for (char *p = t; *p; p++)
        if (*p == '\n') *p = '\r';
    send_str(t);
    free(t);
}

static void cell_at(int x, int y, int *line, int *col) {
    int r = (y - PAD) / CELL_H, c = (x - PAD + CELL_W / 2) / CELL_W;
    if (r < 0) r = 0;
    if (r >= rows) r = rows - 1;
    if (c < 0) c = 0;
    if (c > cols) c = cols;
    *line = hist_n - view + r;
    *col = c;
}

static void set_view(int v) {
    if (v < 0) v = 0;
    if (v > hist_n) v = hist_n;
    view = v;
    ui_widget_redraw(canvas);
}

static bool event(ui_widget *w, const ui_event *e, void *data) {
    switch (e->type) {
    case UI_EVENT_FOCUS:
    case UI_EVENT_BLUR:
        focused = e->type == UI_EVENT_FOCUS;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_ENTER: ui_window_set_cursor(win, CURSOR_TEXT); return true;
    case UI_EVENT_WHEEL: set_view(view - e->wheel * 3); return true;
    case UI_EVENT_MOUSE_DOWN:
        if (e->button == 3 || e->button == 2) { // middle (code 3) or right button pastes
            paste();
            return true;
        }
        cell_at(e->x, e->y, &sel_a_line, &sel_a_col);
        sel_b_line = sel_a_line, sel_b_col = sel_a_col;
        selecting = true;
        have_sel = false;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_MOVE:
        if (!selecting) return true;
        cell_at(e->x, e->y, &sel_b_line, &sel_b_col);
        have_sel = sel_a_line != sel_b_line || sel_a_col != sel_b_col;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_UP:
        if (selecting && have_sel) copy_selection();
        selecting = false;
        return true;
    case UI_EVENT_KEY: {
        bool shift = e->mods & UI_MOD_SHIFT, ctrl = e->mods & UI_MOD_CTRL;
        if (ctrl && shift && (e->ch == 3 || e->key == KEY_C)) { // Ctrl+Shift+C
            copy_selection();
            return true;
        }
        if (ctrl && shift && (e->ch == 22 || e->key == KEY_V)) { // Ctrl+Shift+V
            paste();
            return true;
        }
        if (shift && e->key == KEY_PAGEUP) {
            set_view(view + rows - 1);
            return true;
        }
        if (shift && e->key == KEY_PAGEDOWN) {
            set_view(view - (rows - 1));
            return true;
        }
        if (view) set_view(0);
        if (have_sel) {
            have_sel = false;
            ui_widget_redraw(w);
        }
        switch (e->key) {
        case KEY_UP: send_str("\033[A"); return true;
        case KEY_DOWN: send_str("\033[B"); return true;
        case KEY_RIGHT: send_str("\033[C"); return true;
        case KEY_LEFT: send_str("\033[D"); return true;
        case KEY_HOME: send_str("\033[H"); return true;
        case KEY_END: send_str("\033[F"); return true;
        case KEY_DELETE: send_str("\033[3~"); return true;
        case KEY_INSERT: send_str("\033[2~"); return true;
        case KEY_PAGEUP: send_str("\033[5~"); return true;
        case KEY_PAGEDOWN: send_str("\033[6~"); return true;
        case KEY_BACKSPACE: send_str("\x7f"); return true;
        case KEY_ENTER:
        case KEY_KPENTER: send_str("\r"); return true;
        case KEY_TAB: send_str("\t"); return true;
        case KEY_ESC: send_str("\033"); return true;
        }
        if (e->ch) {
            char u[5] = {0};
            if (e->mods & UI_MOD_ALT) send_str("\033");
            utf8_encode(e->ch, u);
            send_str(u);
        }
        return true;
    }
    }
    return false;
}

// --- the shell ----------------------------------------------------------------------------

static void readable(int fd, void *data) {
    char buf[16384];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n <= 0) { // the shell exited
        ui_unwatch_fd(fd);
        ui_quit();
        return;
    }
    for (ssize_t i = 0; i < n; i++) feed((unsigned char)buf[i]);
    if (view) view += 0; // stay where the user scrolled to
    ui_widget_redraw(canvas);
}

static bool closing(ui_window *w, void *data) {
    ui_quit();
    return true;
}

int main(int argc, char **argv) {
    if (ui_init() < 0) return 1;
    resize(88, 26);
    int slave;
    struct winsize ws = {rows, cols, 0, 0};
    if (openpty(&master, &slave, 0, 0, &ws) < 0) {
        perror("terminal: openpty");
        return 1;
    }
    child = fork();
    if (child == 0) {
        close(master);
        dup2(slave, 0);
        dup2(slave, 1);
        dup2(slave, 2);
        if (slave > 2) close(slave);
        for (int fd = 3; fd < 64; fd++) close(fd);
        setenv("TERM", "xterm", 1);
        if (argc > 1) execvp(argv[1], argv + 1);
        else execl("/bin/sh", "sh", (char *)0);
        _exit(127);
    }
    close(slave);
    win = ui_window_new("Terminal", cols * CELL_W + 2 * PAD, rows * CELL_H + 2 * PAD, UI_RESIZABLE);
    ui_window_on_close(win, closing, 0);
    canvas = ui_canvas(draw, event, 0);
    ui_canvas_set_focusable(canvas, true);
    ui_window_set_content(win, canvas);
    ui_watch_fd(master, readable, 0);
    ui_window_show(win);
    ui_run();
    close(master);
    kill(child, SIGHUP); // in case the shell is busy running something
    waitpid(child, 0, 0);
    return 0;
}
