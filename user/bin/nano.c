// nano: a small full-screen text editor that works like GNU nano.
// Usage: nano [-l] [-v] [-x] [+LINE[,COLUMN]] [FILE]
//   -l  show line numbers      -v  view only (no changes)
//   -x  hide the two help lines at the bottom
//
// The keys are nano's: ^O writes the file, ^X exits, ^W searches, ^\ replaces,
// ^K cuts the line (or the marked text), ^U pastes, ^_ goes to a line,
// M-U / M-E undo and redo, M-A sets the mark. ^G shows them all.
//
// It draws with a few VT100 sequences (cursor position, erase to end of line,
// colours) that both the text console and the desktop Terminal understand,
// and redraws only the screen rows that changed.
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#define VERSION "1.0"
#define TABSIZE 8

// --- the buffer: an array of lines without their newlines ---------------------

struct line {
    char *s;
    int len, cap;
};

static struct line *lines;
static int nlines, lines_cap;
static int cy, cx;             // cursor: line and byte in it
static int want_col = -1;      // display column Up and Down try to keep
static int top;                // first line on screen
static bool modified, dos_format, view_only, show_numbers, no_help;
static bool mark_set;
static int mark_y, mark_x;
static char filename[1024];

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        write(1, "\033[2J\033[Hnano: out of memory\r\n", 29);
        exit(1);
    }
    return p;
}

static void line_reserve(struct line *l, int n) {
    if (n + 1 <= l->cap) return;
    int cap = l->cap ? l->cap : 16;
    while (cap < n + 1) cap *= 2;
    l->s = xrealloc(l->s, cap);
    l->cap = cap;
}

// Puts a new line with text s at index at.
static void insert_line(int at, const char *s, int n) {
    if (nlines == lines_cap) {
        lines_cap = lines_cap ? lines_cap * 2 : 64;
        lines = xrealloc(lines, lines_cap * sizeof(*lines));
    }
    memmove(lines + at + 1, lines + at, (nlines - at) * sizeof(*lines));
    nlines++;
    char *t = xrealloc(0, n + 1);
    memcpy(t, s, n);
    t[n] = 0;
    lines[at] = (struct line){t, n, n + 1};
}

static void delete_line(int at) {
    free(lines[at].s);
    memmove(lines + at, lines + at + 1, (nlines - at - 1) * sizeof(*lines));
    nlines--;
}

static void clear_buffer(void) {
    while (nlines) delete_line(nlines - 1);
}

// Replaces the buffer with text (lines split at \n). With dos, \r\n ends a line.
static void set_text(const char *text, size_t len) {
    clear_buffer();
    size_t start = 0;
    for (size_t i = 0; i <= len; i++)
        if (i == len || text[i] == '\n') {
            insert_line(nlines, text + start, i - start);
            start = i + 1;
        }
}

// The buffer as one string, lines joined by \n (newline after the last line
// only if with_last is set and that line is not empty).
static char *get_text(size_t *len_out, bool for_file) {
    size_t len = 0;
    const char *nl = for_file && dos_format ? "\r\n" : "\n";
    size_t nll = strlen(nl);
    for (int i = 0; i < nlines; i++) len += lines[i].len + nll;
    char *t = xrealloc(0, len + 1), *p = t;
    for (int i = 0; i < nlines; i++) {
        memcpy(p, lines[i].s, lines[i].len);
        p += lines[i].len;
        bool last = i == nlines - 1;
        if (!last || (for_file && lines[i].len > 0)) memcpy(p, nl, nll), p += nll;
    }
    *p = 0;
    *len_out = p - t;
    return t;
}

// --- characters and columns -----------------------------------------------------

static bool is_cont(unsigned char c) { return c >= 0x80 && c < 0xC0; }

static int next_char(const struct line *l, int i) {
    if (i >= l->len) return l->len;
    i++;
    while (i < l->len && is_cont(l->s[i])) i++;
    return i;
}

static int prev_char(const struct line *l, int i) {
    if (i <= 0) return 0;
    i--;
    while (i > 0 && is_cont(l->s[i])) i--;
    return i;
}

// How many columns the byte c takes when it starts at column col.
static int width_at(unsigned char c, int col) {
    if (c == '\t') return TABSIZE - col % TABSIZE;
    if (c < 0x20 || c == 0x7F) return 2; // shown as ^X
    if (is_cont(c)) return 0;
    return 1;
}

static int col_of(const struct line *l, int idx) {
    int col = 0;
    for (int i = 0; i < idx && i < l->len; i++) col += width_at(l->s[i], col);
    return col;
}

// The byte index of the last character that starts at or before column col.
static int idx_of_col(const struct line *l, int col) {
    int c = 0, i = 0;
    while (i < l->len) {
        int n = next_char(l, i), w = 0;
        for (int j = i; j < n; j++) w += width_at(l->s[j], c + w);
        if (c + w > col) break;
        c += w;
        i = n;
    }
    return i;
}

// --- undo: snapshots of the whole buffer ----------------------------------------

struct snap {
    char *text;
    size_t len;
    int cy, cx;
    bool modified;
};

#define UNDO_MAX 256
static struct snap undo_stack[UNDO_MAX], redo_stack[UNDO_MAX];
static int n_undo, n_redo;
static int last_group = -1, last_group_line = -1; // so a run of typing is one undo step

enum { G_TYPE, G_BACKSPACE, G_DELETE, G_OTHER };

static struct snap take_snap(void) {
    struct snap s;
    s.text = get_text(&s.len, false);
    s.cy = cy, s.cx = cx, s.modified = modified;
    return s;
}

static void free_snaps(struct snap *st, int *n) {
    while (*n) free(st[--*n].text);
}

static void push_snap(struct snap *st, int *n, struct snap s) {
    if (*n == UNDO_MAX) {
        free(st[0].text);
        memmove(st, st + 1, (UNDO_MAX - 1) * sizeof(*st));
        (*n)--;
    }
    st[(*n)++] = s;
}

// Called before every change. Runs of typing, backspacing or deleting on one
// line make a single undo step, as in nano.
static void before_edit(int group) {
    if (group != G_OTHER && group == last_group && cy == last_group_line) return;
    push_snap(undo_stack, &n_undo, take_snap());
    free_snaps(redo_stack, &n_redo);
    last_group = group, last_group_line = cy;
}

static void restore_snap(struct snap s) {
    set_text(s.text, s.len);
    cy = s.cy < nlines ? s.cy : nlines - 1;
    cx = s.cx <= lines[cy].len ? s.cx : lines[cy].len;
    modified = s.modified;
    free(s.text);
}

// --- editing primitives ------------------------------------------------------------

// Inserts text (which may hold newlines) at the cursor; the cursor ends after it.
static void insert_text(const char *s, size_t n) {
    size_t start = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && s[i] != '\n') continue;
        struct line *l = &lines[cy];
        int k = i - start;
        line_reserve(l, l->len + k);
        memmove(l->s + cx + k, l->s + cx, l->len - cx + 1);
        memcpy(l->s + cx, s + start, k);
        l->len += k;
        cx += k;
        if (i < n) { // split the line at the cursor
            insert_line(cy + 1, l->s + cx, l->len - cx);
            l = &lines[cy];
            l->len = cx;
            l->s[cx] = 0;
            cy++, cx = 0;
        }
        start = i + 1;
    }
    modified = true;
}

static bool pos_before(int y1, int x1, int y2, int x2) { return y1 < y2 || (y1 == y2 && x1 < x2); }

// Copies the text from (y1,x1) to (y2,x2) into a new string.
static char *copy_range(int y1, int x1, int y2, int x2, size_t *len) {
    size_t cap = 1;
    for (int y = y1; y <= y2; y++) cap += lines[y].len + 1;
    char *t = xrealloc(0, cap), *p = t;
    for (int y = y1; y <= y2; y++) {
        int a = y == y1 ? x1 : 0, b = y == y2 ? x2 : lines[y].len;
        memcpy(p, lines[y].s + a, b - a);
        p += b - a;
        if (y < y2) *p++ = '\n';
    }
    *p = 0;
    *len = p - t;
    return t;
}

// Removes the text from (y1,x1) to (y2,x2); the cursor goes to (y1,x1).
static void delete_range(int y1, int x1, int y2, int x2) {
    struct line *a;
    const struct line *b = &lines[y2];
    int tail = b->len - x2;
    char *rest = xrealloc(0, tail + 1);
    memcpy(rest, b->s + x2, tail);
    for (int y = y2; y > y1; y--) delete_line(y);
    a = &lines[y1];
    line_reserve(a, x1 + tail);
    memcpy(a->s + x1, rest, tail);
    a->len = x1 + tail;
    a->s[a->len] = 0;
    free(rest);
    cy = y1, cx = x1;
    modified = true;
}

// --- the terminal ---------------------------------------------------------------

static struct termios saved_tio;
static int rows = 24, cols = 80;
static char **shown; // what each screen row shows now (NULL: unknown)
static int shown_rows;

static char *out;
static size_t out_len, out_cap;

static void put(const char *s, size_t n) {
    if (out_len + n > out_cap) {
        out_cap = (out_len + n) * 2 + 256;
        out = xrealloc(out, out_cap);
    }
    memcpy(out + out_len, s, n);
    out_len += n;
}

static void puts_out(const char *s) { put(s, strlen(s)); }

static void flush_out(void) {
    size_t off = 0;
    while (off < out_len) {
        ssize_t n = write(1, out + off, out_len - off);
        if (n <= 0) break;
        off += n;
    }
    out_len = 0;
}

static void forget_screen(void) {
    for (int i = 0; i < shown_rows; i++) free(shown[i]), shown[i] = 0;
}

// Reads the window size; true if it changed.
static bool read_size(void) {
    struct winsize ws;
    int r = rows, c = cols;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_row && ws.ws_col) rows = ws.ws_row, cols = ws.ws_col;
    if (rows > 500) rows = 500;
    if (cols > 1000) cols = 1000;
    if (rows != shown_rows) {
        forget_screen();
        shown = xrealloc(shown, rows * sizeof(*shown));
        for (int i = shown_rows; i < rows; i++) shown[i] = 0;
        shown_rows = rows;
    }
    if (r != rows || c != cols) {
        forget_screen();
        return true;
    }
    return false;
}

static void restore_terminal(void) {
    tcsetattr(0, TCSAFLUSH, &saved_tio);
    const char *s = "\033[0m\033[2J\033[H\033[?25h\033[?1049l";
    write(1, s, strlen(s));
}

// --- reading keys ---------------------------------------------------------------

enum {
    K_UP = 0x100, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_PGUP, K_PGDN, K_DEL, K_INS, K_NONE,
    K_META = 0x1000, // Alt or Esc followed by a key
};
#undef CTRL
#define CTRL(c) ((c) & 0x1F)

static bool byte_ready(int ms) {
    struct pollfd p = {0, POLLIN, 0};
    return poll(&p, 1, ms) > 0;
}

static int read_byte(void) {
    unsigned char c;
    for (;;) {
        ssize_t n = read(0, &c, 1);
        if (n == 1) return c;
        if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) return -1;
    }
}

static int read_escape(void) {
    if (!byte_ready(60)) return 0x1B; // Esc on its own
    int c = read_byte();
    if (c != '[' && c != 'O') {
        if (c == 0x1B) return 0x1B;
        return c >= 'A' && c <= 'Z' ? K_META | (c + 32) : K_META | c;
    }
    int param = 0;
    for (;;) {
        c = read_byte();
        if (c < 0) return K_NONE;
        if (c >= '0' && c <= '9') param = param * 10 + (c - '0');
        else if (c != ';') break;
    }
    switch (c) {
    case 'A': return K_UP;
    case 'B': return K_DOWN;
    case 'C': return K_RIGHT;
    case 'D': return K_LEFT;
    case 'H': return K_HOME;
    case 'F': return K_END;
    case '~':
        switch (param) {
        case 1: case 7: return K_HOME;
        case 4: case 8: return K_END;
        case 2: return K_INS;
        case 3: return K_DEL;
        case 5: return K_PGUP;
        case 6: return K_PGDN;
        }
    }
    return K_NONE;
}

static void draw(void);
static bool redraw_all;

// Waits for a key, redrawing if the window changes size meanwhile.
static int get_key(void) {
    for (;;) {
        if (byte_ready(250)) break;
        if (read_size()) draw();
    }
    int c = read_byte();
    if (c < 0) { // the terminal went away
        restore_terminal();
        exit(1);
    }
    if (c == 0x1B) return read_escape();
    if (c == 0x7F) return CTRL('H');
    return c;
}

// --- messages and the help lines ----------------------------------------------------

static char status[256];

static void message(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void message(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status, sizeof(status), fmt, ap);
    va_end(ap);
}

struct shortcut {
    const char *key, *label;
};

static const struct shortcut main_keys[] = {
    {"^G", "Help"},       {"^X", "Exit"},      {"^O", "Write Out"}, {"^R", "Read File"},
    {"^W", "Where Is"},   {"^\\", "Replace"},  {"^K", "Cut"},       {"^U", "Paste"},
    {"^C", "Location"},   {"^_", "Go To Line"}, {"M-U", "Undo"},    {"M-E", "Redo"},
    {"M-A", "Set Mark"},  {"M-6", "Copy"},     {"M-W", "Next"},     {"M-Q", "Previous"},
    {0, 0},
};
static const struct shortcut view_keys[] = {
    {"^G", "Help"},     {"^X", "Exit"},       {"^W", "Where Is"}, {"M-W", "Next"},
    {"^C", "Location"}, {"^_", "Go To Line"}, {"^Y", "Prev Page"}, {"^V", "Next Page"},
    {0, 0},
};
static const struct shortcut prompt_keys[] = {{"^G", "Help"}, {"^C", "Cancel"}, {0, 0}};
static const struct shortcut yesno_keys[] = {{" Y", "Yes"}, {" N", "No"}, {"^C", "Cancel"}, {0, 0}};
static const struct shortcut replace_keys[] = {{" Y", "Yes"}, {" N", "No"}, {" A", "All"}, {"^C", "Cancel"}, {0, 0}};
static const struct shortcut help_keys[] = {{"^X", "Exit Help"}, {"^Y", "Prev Page"}, {"^V", "Next Page"}, {0, 0}};

static const struct shortcut *cur_keys = main_keys;
static const char *prompt_label; // a question on the status line, if any
static const char *prompt_text;  // and what is typed after it
static int prompt_cursor;

// --- drawing ---------------------------------------------------------------------

#define A_NORMAL 0
#define A_REVERSE 1
#define A_DIM 2

struct row {
    char *s;
    size_t len, cap;
    int col, attr;
};

static void row_raw(struct row *r, const char *s, size_t n) {
    if (r->len + n + 1 > r->cap) {
        r->cap = (r->len + n + 1) * 2 + 64;
        r->s = xrealloc(r->s, r->cap);
    }
    memcpy(r->s + r->len, s, n);
    r->len += n;
    r->s[r->len] = 0;
}

static void row_attr(struct row *r, int a) {
    if (a == r->attr) return;
    r->attr = a;
    row_raw(r, a == A_REVERSE ? "\033[0;30;47m" : a == A_DIM ? "\033[0;90m" : "\033[0m",
            a == A_REVERSE ? 10 : a == A_DIM ? 7 : 4);
}

// Adds visible text that takes n columns.
static void row_text(struct row *r, const char *s, size_t n, int width) {
    row_raw(r, s, n);
    r->col += width;
}

static void row_spaces(struct row *r, int n) {
    while (n-- > 0) row_text(r, " ", 1, 1);
}

// Puts the row on the screen at y, unless it already shows that.
static void row_emit(struct row *r, int y) {
    row_attr(r, A_NORMAL);
    if (shown[y] && strcmp(shown[y], r->s) == 0) return;
    char pos[24];
    put(pos, snprintf(pos, sizeof(pos), "\033[%d;1H", y + 1));
    put(r->s, r->len);
    // Erase the rest, unless the row is full: there the cursor already
    // wrapped (or waits to), and erasing would wipe a character.
    if (r->col < cols) puts_out("\033[K");
    free(shown[y]);
    shown[y] = strdup(r->s);
}

static int edit_rows(void) {
    int n = rows - 2 - (no_help ? 0 : 2);
    return n < 1 ? 1 : n;
}

static int gutter_width(void) {
    if (!show_numbers) return 0;
    int d = 1;
    for (int n = nlines; n >= 10; n /= 10) d++;
    return d + 1 < cols / 2 ? d + 1 : 0;
}

// The first column shown of a line whose cursor is at column col.
static int page_start(int col, int avail) {
    if (col < avail - 1 || avail < 10) return 0;
    int chunk = avail - 8;
    return ((col - (avail - 1)) / chunk + 1) * chunk;
}

static bool in_mark(int y, int x) {
    if (!mark_set) return false;
    int y1 = mark_y, x1 = mark_x, y2 = cy, x2 = cx;
    if (pos_before(y2, x2, y1, x1)) y1 = cy, x1 = cx, y2 = mark_y, x2 = mark_x;
    return !pos_before(y, x, y1, x1) && pos_before(y, x, y2, x2);
}

// A highlighted span (a search match being asked about).
static int hl_y = -1, hl_x1, hl_x2;

static void draw_line(struct row *r, int y, int start, int avail) {
    const struct line *l = &lines[y];
    if (start > 0) {
        row_attr(r, A_NORMAL);
        row_text(r, "<", 1, 1);
    }
    int col = 0;
    for (int i = 0; i < l->len; i++) {
        unsigned char c = l->s[i];
        int w = width_at(c, col);
        int vis0 = col - start; // screen column (relative to the text area)
        col += w;
        if (vis0 + w <= (start > 0 ? 1 : 0)) continue; // scrolled off to the left (or under the <)
        bool more = next_char(l, i) < l->len;
        if (vis0 + w > avail - 1 && (more || vis0 + w > avail)) { // reaches the last column
            row_attr(r, A_NORMAL);
            row_spaces(r, avail - 1 - (r->col - (cols - avail)));
            row_text(r, ">", 1, 1);
            return;
        }
        bool hl = in_mark(y, i) || (y == hl_y && i >= hl_x1 && i < hl_x2);
        row_attr(r, hl ? A_REVERSE : A_NORMAL);
        if (c == '\t') {
            int skip = vis0 < (start > 0 ? 1 : 0) ? (start > 0 ? 1 : 0) - vis0 : 0;
            row_spaces(r, w - skip);
        } else if (c < 0x20 || c == 0x7F) {
            char s[2] = {'^', c == 0x7F ? '?' : c + 64};
            if (vis0 < (start > 0 ? 1 : 0)) row_text(r, s + 1, 1, 1);
            else row_text(r, s, 2, 2);
        } else {
            row_text(r, (const char *)&l->s[i], 1, w);
        }
    }
    // the mark runs on past the end of this line
    if (mark_set && in_mark(y, l->len) && y != (pos_before(cy, cx, mark_y, mark_x) ? mark_y : cy)) {
        row_attr(r, A_REVERSE);
        row_text(r, " ", 1, 1);
    }
}

static void draw_shortcuts(struct row *r, const struct shortcut *k, int from, int per_row, int y) {
    int width = per_row > 0 ? cols / per_row : cols;
    int limit = y == rows - 1 ? cols - 1 : cols; // never the very last cell: it would scroll
    for (int i = 0; i < per_row && k[from + i].key; i++) {
        const struct shortcut *s = &k[from + i];
        int start = r->col, kl = strlen(s->key), ll = strlen(s->label);
        if (start + kl > limit) break;
        row_attr(r, A_REVERSE);
        row_text(r, s->key, kl, kl);
        row_attr(r, A_NORMAL);
        int room = limit - r->col;
        if (room > 0) row_text(r, " ", 1, 1), room--;
        int n = ll < room ? ll : room;
        if (n > width - kl - 1) n = width - kl - 1 > 0 ? width - kl - 1 : 0;
        row_text(r, s->label, n, n);
        int pad = start + width - r->col;
        if (r->col + pad > limit) pad = limit - r->col;
        if (i + 1 < per_row && k[from + i + 1].key) row_spaces(r, pad);
    }
}

static const char *help_text[] = {
    "nano help",
    "",
    "Type to insert text; the arrow keys, Home, End, Page Up and Page Down move.",
    "In the lists below ^ means Ctrl and M- means Alt (or Esc, then the key).",
    "",
    " ^G         Show this help             ^X         Exit, asking to save",
    " ^O         Write the file (Save As)   ^S         Save without asking",
    " ^R         Insert another file        ^L         Redraw the screen",
    "",
    " ^W         Search forward             M-W        Search again, forward",
    " ^\\  M-R    Search and replace         M-Q        Search again, backward",
    " ^_  M-G    Go to a line (LINE,COL)    ^C         Show the cursor position",
    "",
    " ^K         Cut the line or the mark   ^U         Paste what was cut",
    " M-A  ^^    Set or unset the mark      M-6        Copy the line or the mark",
    " M-U        Undo                       M-E        Redo",
    " ^D  Del    Delete under the cursor    ^H  Bksp   Delete before the cursor",
    " Tab        Insert a tab               M-N  M-#   Line numbers on or off",
    "",
    " ^A  Home   Start of the line          ^E  End    End of the line",
    " ^P  Up     Previous line              ^N  Down   Next line",
    " ^B  Left   Back one character         ^F  Right  Forward one character",
    " ^Y  PgUp   Previous page              ^V  PgDn   Next page",
    " M-\\        First line                 M-/        Last line",
    "",
    "Consecutive ^K cuts are kept together, so ^K ^K ^K then ^U moves three lines.",
    "Lines wider than the screen scroll sideways when the cursor is on them;",
    "> at the right edge means a line goes on.",
};
#define HELP_LINES ((int)(sizeof(help_text) / sizeof(help_text[0])))
static bool in_help;
static int help_top;

static void draw(void) {
    read_size();
    if (redraw_all) {
        forget_screen();
        puts_out("\033[0m\033[2J");
        redraw_all = false;
    }
    puts_out("\033[?25l");
    struct row r = {0};
    int er = edit_rows(), gw = gutter_width(), avail = cols - gw;

    // title bar
    r.len = 0, r.col = 0, r.attr = -1;
    row_attr(&r, A_REVERSE);
    char left[32], right[32];
    snprintf(left, sizeof(left), "  exs nano %s", VERSION);
    const char *name = in_help ? "Help" : *filename ? filename : "New Buffer";
    snprintf(right, sizeof(right), "%s  ", in_help ? "" : view_only ? "View" : modified ? "Modified" : "");
    int ll = strlen(left), nl = strlen(name), rl = strlen(right);
    if (ll + nl + rl + 2 > cols) ll = 0;
    if (nl + rl > cols) nl = cols - rl > 0 ? cols - rl : 0;
    row_text(&r, left, ll, ll);
    int npos = (cols - nl) / 2;
    if (npos < ll + 1 && ll) npos = ll + 1;
    row_spaces(&r, npos - r.col);
    row_text(&r, name + (strlen(name) - nl), nl, nl); // keep the end of a long name
    row_spaces(&r, cols - rl - r.col);
    if (r.col + rl <= cols) row_text(&r, right, rl, rl);
    row_emit(&r, 0);

    // the text (or the help)
    if (cy < top) top = cy;
    if (cy >= top + er) top = cy - er + 1;
    int cur_start = page_start(col_of(&lines[cy], cx), avail);
    for (int i = 0; i < er; i++) {
        r.len = 0, r.col = 0, r.attr = -1;
        row_attr(&r, A_NORMAL);
        if (in_help) {
            int h = help_top + i;
            if (h < HELP_LINES) {
                int n = strlen(help_text[h]);
                if (n > cols) n = cols;
                row_text(&r, help_text[h], n, n);
            }
        } else if (top + i < nlines) {
            int y = top + i;
            if (gw) {
                char num[16];
                snprintf(num, sizeof(num), "%*d ", gw - 1, y + 1);
                row_attr(&r, A_DIM);
                row_text(&r, num, gw, gw);
            }
            draw_line(&r, y, y == cy ? cur_start : 0, avail);
        }
        row_emit(&r, 1 + i);
    }

    // the status line: a prompt, a message or nothing
    int sy = 1 + er, cur_y = 1 + cy - top, cur_x = gw + col_of(&lines[cy], cx) - cur_start;
    r.len = 0, r.col = 0, r.attr = -1;
    row_attr(&r, A_NORMAL);
    if (prompt_label) {
        int pl = strlen(prompt_label), tl = strlen(prompt_text);
        if (pl > cols - 1) pl = cols - 1;
        row_attr(&r, A_REVERSE);
        row_text(&r, prompt_label, pl, pl);
        row_attr(&r, A_NORMAL);
        int room = cols - pl - 1, from = 0;
        if (prompt_cursor > room) from = prompt_cursor - room;
        int n = tl - from < room ? tl - from : room;
        if (n > 0) row_text(&r, prompt_text + from, n, n);
        cur_y = sy, cur_x = pl + prompt_cursor - from;
    } else if (*status) {
        char s[300];
        int n = snprintf(s, sizeof(s), "[ %s ]", status);
        if (n > cols) n = cols;
        row_spaces(&r, (cols - n) / 2);
        row_attr(&r, A_REVERSE);
        row_text(&r, s, n, n);
    }
    row_emit(&r, sy);

    if (!no_help && rows >= 4) {
        const struct shortcut *k = in_help ? help_keys : cur_keys;
        int nk = 0;
        while (k[nk].key) nk++;
        int per_row = (nk + 1) / 2;
        int fit = cols / 13 > 0 ? cols / 13 : 1;
        if (per_row > fit) per_row = fit;
        for (int i = 0; i < 2; i++) {
            r.len = 0, r.col = 0, r.attr = -1;
            row_attr(&r, A_NORMAL);
            // first row: even entries; second row: odd ones (nano's layout)
            struct shortcut pick[16];
            int np = 0;
            for (int j = i; j < nk && np < per_row && np < 15; j += 2) pick[np++] = k[j];
            pick[np] = (struct shortcut){0, 0};
            draw_shortcuts(&r, pick, 0, per_row, rows - 2 + i);
            row_emit(&r, rows - 2 + i);
        }
    }
    free(r.s);

    if (in_help) cur_y = 1, cur_x = 0;
    if (cur_x >= cols) cur_x = cols - 1;
    char pos[32];
    put(pos, snprintf(pos, sizeof(pos), "\033[%d;%dH\033[?25h", cur_y + 1, cur_x + 1));
    flush_out();
}

// --- prompts on the status line -----------------------------------------------------

// Asks for a line of text. Returns false if cancelled with ^C (or Esc).
static bool prompt(const char *label, char *buf, size_t cap) {
    const struct shortcut *keys = cur_keys;
    cur_keys = prompt_keys;
    prompt_label = label;
    prompt_text = buf;
    size_t len = strlen(buf);
    prompt_cursor = len;
    bool ok = false;
    for (;;) {
        draw();
        int k = get_key();
        if (k == '\r' || k == '\n') {
            ok = true;
            break;
        }
        if (k == CTRL('C') || k == 0x1B) {
            message("Cancelled");
            break;
        }
        if (k == CTRL('G')) {
            message("Type and press Enter; ^C cancels");
        } else if (k == CTRL('H')) {
            if (prompt_cursor > 0) {
                memmove(buf + prompt_cursor - 1, buf + prompt_cursor, len - prompt_cursor + 1);
                prompt_cursor--, len--;
            }
        } else if (k == K_DEL || k == CTRL('D')) {
            if ((size_t)prompt_cursor < len) {
                memmove(buf + prompt_cursor, buf + prompt_cursor + 1, len - prompt_cursor);
                len--;
            }
        } else if (k == K_LEFT || k == CTRL('B')) {
            if (prompt_cursor > 0) prompt_cursor--;
        } else if (k == K_RIGHT || k == CTRL('F')) {
            if ((size_t)prompt_cursor < len) prompt_cursor++;
        } else if (k == K_HOME || k == CTRL('A')) {
            prompt_cursor = 0;
        } else if (k == K_END || k == CTRL('E')) {
            prompt_cursor = len;
        } else if (k == CTRL('U') || k == CTRL('K')) {
            buf[0] = 0, len = 0, prompt_cursor = 0;
        } else if ((k >= 0x20 && k < 0x7F) || (k >= 0x80 && k < 0x100) || k == '\t') {
            if (len + 1 < cap) {
                memmove(buf + prompt_cursor + 1, buf + prompt_cursor, len - prompt_cursor + 1);
                buf[prompt_cursor++] = k;
                len++;
            }
        }
    }
    prompt_label = 0;
    cur_keys = keys;
    return ok;
}

// Asks a question answered with one key. Returns 'y', 'n', 'a' (if allowed) or 0.
static int ask(const char *question, bool allow_all) {
    const struct shortcut *keys = cur_keys;
    cur_keys = allow_all ? replace_keys : yesno_keys;
    prompt_label = question;
    prompt_text = "";
    prompt_cursor = 0;
    int answer;
    for (;;) {
        draw();
        int k = get_key();
        if (k == 'y' || k == 'Y') answer = 'y';
        else if (k == 'n' || k == 'N') answer = 'n';
        else if (allow_all && (k == 'a' || k == 'A')) answer = 'a';
        else if (k == CTRL('C') || k == 0x1B) answer = 0;
        else continue;
        break;
    }
    prompt_label = 0;
    cur_keys = keys;
    return answer;
}

// --- files --------------------------------------------------------------------------

static int count_lines(void) { return nlines - (lines[nlines - 1].len == 0 ? 1 : 0); }

// Reads a whole file. Returns NULL with errno set on failure.
static char *slurp(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        close(fd);
        errno = EISDIR;
        return 0;
    }
    size_t cap = 4096, n = 0;
    char *buf = xrealloc(0, cap);
    for (;;) {
        if (n == cap) buf = xrealloc(buf, cap *= 2);
        ssize_t r = read(fd, buf + n, cap - n);
        if (r < 0) {
            int e = errno;
            free(buf), close(fd);
            errno = e;
            return 0;
        }
        if (r == 0) break;
        n += r;
    }
    close(fd);
    *len = n;
    return buf;
}

// Turns \r\n into \n; returns true if every line ended with \r\n.
static bool strip_cr(char *t, size_t *len) {
    size_t crlf = 0, lf = 0, j = 0;
    for (size_t i = 0; i < *len; i++) {
        if (t[i] == '\n') {
            lf++;
            if (j > 0 && t[j - 1] == '\r') crlf++, j--;
        }
        t[j++] = t[i];
    }
    if (lf == 0 || crlf != lf) return false;
    *len = j;
    return true;
}

static void open_file(const char *path) {
    snprintf(filename, sizeof(filename), "%s", path);
    size_t len;
    char *t = slurp(path, &len);
    if (!t) {
        if (errno == ENOENT) message("New File");
        else message("Error reading %s: %s", path, strerror(errno));
        set_text("", 0);
        if (errno == EISDIR) *filename = 0;
        return;
    }
    // only convert files that are all \r\n; mixed ones keep their \r as ^M
    char *copy = xrealloc(0, len + 1);
    memcpy(copy, t, len);
    size_t clen = len;
    if (strip_cr(copy, &clen)) {
        dos_format = true;
        set_text(copy, clen);
    } else {
        set_text(t, len);
    }
    free(copy);
    free(t);
    int n = count_lines();
    message("Read %d line%s%s", n, n == 1 ? "" : "s", dos_format ? " (Converted from DOS format)" : "");
}

static bool write_file(const char *path) {
    size_t len;
    char *t = get_text(&len, true);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        message("Error writing %s: %s", path, strerror(errno));
        free(t);
        return false;
    }
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, t + off, len - off);
        if (n <= 0) {
            message("Error writing %s: %s", path, strerror(n < 0 ? errno : ENOSPC));
            close(fd), free(t);
            return false;
        }
        off += n;
    }
    free(t);
    if (close(fd) < 0) {
        message("Error writing %s: %s", path, strerror(errno));
        return false;
    }
    // nano's last line always ends in a newline: show the empty line after it
    if (lines[nlines - 1].len > 0) insert_line(nlines, "", 0);
    int n = count_lines();
    message("Wrote %d line%s", n, n == 1 ? "" : "s");
    if (strcmp(path, filename) != 0) snprintf(filename, sizeof(filename), "%s", path);
    modified = false;
    return true;
}

// ^O: asks for the name (defaulting to the current one), then writes.
static bool write_out(bool ask_name) {
    if (view_only) {
        message("Key is invalid in view mode");
        return false;
    }
    char name[1024];
    snprintf(name, sizeof(name), "%s", filename);
    if (ask_name || !*name) {
        if (!prompt("File Name to Write: ", name, sizeof(name))) return false;
        if (!*name) {
            message("Cancelled");
            return false;
        }
        struct stat st;
        if (strcmp(name, filename) != 0 && stat(name, &st) == 0 && ask("File exists -- OVERWRITE ? ", false) != 'y') {
            message("Cancelled");
            return false;
        }
    }
    return write_file(name);
}

static void read_file(void) {
    char name[1024] = "";
    if (!prompt("File to insert [from ./]: ", name, sizeof(name)) || !*name) return;
    size_t len;
    char *t = slurp(name, &len);
    if (!t) {
        message("Error reading %s: %s", name, strerror(errno));
        return;
    }
    strip_cr(t, &len);
    before_edit(G_OTHER);
    insert_text(t, len);
    int n = 1;
    for (size_t i = 0; i < len; i++) n += t[i] == '\n';
    free(t);
    message("Read %d line%s", n, n == 1 ? "" : "s");
}

// --- searching --------------------------------------------------------------------

static char last_search[256];

static int find_in_line(const struct line *l, int from, const char *needle, bool backward, int before) {
    int n = strlen(needle);
    if (!backward) {
        for (int i = from; i + n <= l->len; i++)
            if (strncasecmp(l->s + i, needle, n) == 0) return i;
    } else {
        for (int i = (before < 0 ? l->len : before) - 1; i >= 0; i--)
            if (i + n <= l->len && strncasecmp(l->s + i, needle, n) == 0) return i;
    }
    return -1;
}

static void center_on_cursor(void) {
    int er = edit_rows();
    if (cy < top || cy >= top + er) top = cy - er / 2 > 0 ? cy - er / 2 : 0;
}

// Moves to the next match of needle; true if found. Wraps around the buffer.
static bool find(const char *needle, bool backward, bool quiet) {
    if (!*needle) return false;
    int y = cy, x;
    bool wrapped = false;
    if (!backward) {
        x = find_in_line(&lines[y], next_char(&lines[y], cx), needle, false, 0);
        while (x < 0) {
            if (++y == nlines) y = 0, wrapped = true;
            x = find_in_line(&lines[y], 0, needle, false, 0);
            if (y == cy) {
                if (x < 0 || x > cx) x = -1;
                break;
            }
        }
    } else {
        x = find_in_line(&lines[y], 0, needle, true, cx);
        while (x < 0) {
            if (--y < 0) y = nlines - 1, wrapped = true;
            x = find_in_line(&lines[y], 0, needle, true, -1);
            if (y == cy) {
                if (x < cx) x = -1;
                break;
            }
        }
    }
    if (x < 0) {
        if (!quiet) message("\"%s\" not found", needle);
        return false;
    }
    if (y == cy && x == cx && !quiet) message("This is the only occurrence");
    else if (wrapped && !quiet) message("Search Wrapped");
    cy = y, cx = x, want_col = -1;
    center_on_cursor();
    return true;
}

static void search(bool backward_again, bool again) {
    char buf[256] = "", label[300];
    if (!again || !*last_search) {
        if (*last_search) snprintf(label, sizeof(label), "Search [%s]: ", last_search);
        else snprintf(label, sizeof(label), "Search: ");
        if (!prompt(label, buf, sizeof(buf))) return;
        if (*buf) snprintf(last_search, sizeof(last_search), "%s", buf);
        if (!*last_search) {
            message("Cancelled");
            return;
        }
    }
    find(last_search, backward_again, false);
}

static void replace(void) {
    if (view_only) {
        message("Key is invalid in view mode");
        return;
    }
    char buf[256] = "", with[256] = "", label[300];
    if (*last_search) snprintf(label, sizeof(label), "Search (to replace) [%s]: ", last_search);
    else snprintf(label, sizeof(label), "Search (to replace): ");
    if (!prompt(label, buf, sizeof(buf))) return;
    if (*buf) snprintf(last_search, sizeof(last_search), "%s", buf);
    if (!*last_search) {
        message("Cancelled");
        return;
    }
    if (!prompt("Replace with: ", with, sizeof(with))) return;
    int n = strlen(last_search), wn = strlen(with), count = 0;
    int oy = cy, ox = cx; // where it started: one lap around the buffer
    bool all = false, wrapped = false;
    before_edit(G_OTHER);
    // the first match may be under the cursor itself
    int y = cy, x = find_in_line(&lines[cy], cx, last_search, false, 0);
    for (;;) {
        while (x < 0 && !(wrapped && y >= oy)) {
            if (++y == nlines) y = 0, wrapped = true;
            x = find_in_line(&lines[y], 0, last_search, false, 0);
        }
        // stop after one lap: at the place it started
        if (x < 0 || (wrapped && (y > oy || (y == oy && x + n > ox)))) break;
        cy = y, cx = x;
        center_on_cursor();
        int answer = 'y';
        if (!all) {
            hl_y = y, hl_x1 = x, hl_x2 = x + n;
            answer = ask("Replace this instance? ", true);
            hl_y = -1;
            if (!answer) break;
            if (answer == 'a') all = true;
        }
        if (answer != 'n') {
            delete_range(y, x, y, x + n);
            insert_text(with, wn);
            if (y == oy && x < ox) ox += wn - n; // the start point moved along
            count++;
            x = find_in_line(&lines[y], x + wn, last_search, false, 0);
        } else {
            x = find_in_line(&lines[y], x + 1, last_search, false, 0);
        }
    }
    if (count == 0 && n_undo) free(undo_stack[--n_undo].text); // nothing changed: no undo step
    message("Replaced %d occurrence%s", count, count == 1 ? "" : "s");
}

static void go_to_line(void) {
    char buf[64] = "";
    if (!prompt("Enter line number, column number: ", buf, sizeof(buf)) || !*buf) return;
    char *end;
    long l = strtol(buf, &end, 10), c = 1;
    if (*end == ',' || *end == ' ') c = strtol(end + 1, &end, 10);
    if (*end || l == 0 || c == 0) {
        message("Invalid line or column number");
        return;
    }
    if (l < 0) l = nlines + 1 + l;
    if (l < 1) l = 1;
    if (l > nlines) l = nlines;
    cy = l - 1;
    if (c < 0) c = col_of(&lines[cy], lines[cy].len) + 2 + c;
    cx = idx_of_col(&lines[cy], c > 0 ? c - 1 : 0);
    want_col = -1;
    center_on_cursor();
}

static void location(void) {
    long chars = 0, total = 0;
    for (int i = 0; i < nlines; i++) {
        if (i < cy) chars += lines[i].len + 1;
        total += lines[i].len + (i < nlines - 1);
    }
    chars += cx;
    int col = col_of(&lines[cy], cx) + 1, width = col_of(&lines[cy], lines[cy].len) + 1;
    message("line %d/%d (%d%%), col %d/%d (%d%%), char %ld/%ld (%ld%%)", cy + 1, nlines, (cy + 1) * 100 / nlines,
            col, width, col * 100 / width, chars, total, total ? chars * 100 / total : 0);
}

// --- cutting and pasting -----------------------------------------------------------

static char *cutbuf;
static size_t cut_len;
static bool cut_chain; // the last key was ^K: the next cut adds to the buffer

static void add_to_cutbuf(const char *s, size_t n, bool append) {
    if (!append) cut_len = 0;
    cutbuf = xrealloc(cutbuf, cut_len + n + 1);
    memcpy(cutbuf + cut_len, s, n);
    cut_len += n;
    cutbuf[cut_len] = 0;
}

static void mark_bounds(int *y1, int *x1, int *y2, int *x2) {
    *y1 = mark_y, *x1 = mark_x, *y2 = cy, *x2 = cx;
    if (pos_before(cy, cx, mark_y, mark_x)) *y1 = cy, *x1 = cx, *y2 = mark_y, *x2 = mark_x;
}

static void cut(bool keep) {
    if (view_only && !keep) {
        message("Key is invalid in view mode");
        return;
    }
    if (mark_set) {
        int y1, x1, y2, x2;
        mark_bounds(&y1, &x1, &y2, &x2);
        size_t n;
        char *t = copy_range(y1, x1, y2, x2, &n);
        add_to_cutbuf(t, n, false);
        free(t);
        if (!keep) {
            before_edit(G_OTHER);
            delete_range(y1, x1, y2, x2);
        }
        mark_set = false;
        if (keep) message("Copied %zu byte%s", n, n == 1 ? "" : "s");
        cut_chain = false;
        return;
    }
    bool last = cy == nlines - 1;
    if (last && lines[cy].len == 0) { // nothing to cut on the empty last line
        cut_chain = false;
        return;
    }
    size_t n;
    char *t = copy_range(cy, 0, cy, lines[cy].len, &n);
    t = xrealloc(t, n + 2);
    if (!last) t[n++] = '\n';
    t[n] = 0;
    add_to_cutbuf(t, n, cut_chain);
    free(t);
    if (keep) {
        if (!last) cy++;
        cx = 0;
    } else {
        before_edit(G_OTHER);
        if (last) delete_range(cy, 0, cy, lines[cy].len);
        else delete_range(cy, 0, cy + 1, 0);
    }
    cut_chain = true;
}

static void paste(void) {
    if (view_only) {
        message("Key is invalid in view mode");
        return;
    }
    if (!cut_len) {
        message("Cutbuffer is empty");
        return;
    }
    before_edit(G_OTHER);
    insert_text(cutbuf, cut_len);
}

// --- the main loop ------------------------------------------------------------------

static void move_vert(int dy) {
    int col = want_col >= 0 ? want_col : col_of(&lines[cy], cx);
    int y = cy + dy;
    if (y < 0) y = 0;
    if (y >= nlines) y = nlines - 1;
    cy = y;
    cx = idx_of_col(&lines[cy], col);
    want_col = col;
}

static bool exit_editor(void) {
    if (!modified || view_only) return true;
    int a = ask("Save modified buffer?  ", false);
    if (a == 'n') return true;
    if (a == 'y') return write_out(true);
    message("Cancelled");
    return false;
}

static void toggle_mark(void) {
    mark_set = !mark_set;
    mark_y = cy, mark_x = cx;
    message(mark_set ? "Mark Set" : "Mark Unset");
}

static bool editable(void) {
    if (view_only) message("Key is invalid in view mode");
    return !view_only;
}

static void edit_loop(void) {
    for (;;) {
        draw();
        int k = get_key();
        *status = 0;
        bool keep_col = false, keep_chain = false;
        int er = edit_rows();
        if (in_help) {
            if (k == K_PGDN || k == CTRL('V') || k == K_DOWN) {
                if (help_top + er < HELP_LINES) help_top += k == K_DOWN ? 1 : er;
            } else if (k == K_PGUP || k == CTRL('Y') || k == K_UP) {
                help_top -= k == K_UP ? 1 : er;
                if (help_top < 0) help_top = 0;
            } else {
                in_help = false;
            }
            continue;
        }
        switch (k) {
        case CTRL('X'):
            if (exit_editor()) return;
            break;
        case CTRL('G'):
            in_help = true, help_top = 0;
            break;
        case CTRL('O'): write_out(true); break;
        case CTRL('S'): write_out(false); break;
        case CTRL('R'):
            if (editable()) read_file();
            break;
        case CTRL('W'): search(false, false); break;
        case K_META | 'w': search(false, true); break;
        case K_META | 'q': search(true, true); break;
        case CTRL('\\'):
        case K_META | 'r': replace(); break;
        case CTRL('_'):
        case K_META | 'g': go_to_line(); break;
        case CTRL('C'): location(); break;
        case CTRL('L'): redraw_all = true; break;
        case CTRL('K'):
            cut(false);
            keep_chain = cut_chain;
            break;
        case K_META | '6':
        case K_META | '^':
            cut(true);
            keep_chain = cut_chain;
            break;
        case CTRL('U'): paste(); break;
        case K_META | 'a':
        case CTRL('^'): toggle_mark(); break;
        case K_META | 'u':
            if (!n_undo) message("Nothing to undo");
            else {
                push_snap(redo_stack, &n_redo, take_snap());
                restore_snap(undo_stack[--n_undo]);
                mark_set = false;
                message("Undid an action");
            }
            last_group = -1;
            break;
        case K_META | 'e':
            if (!n_redo) message("Nothing to redo");
            else {
                push_snap(undo_stack, &n_undo, take_snap());
                restore_snap(redo_stack[--n_redo]);
                mark_set = false;
                message("Redid an action");
            }
            last_group = -1;
            break;
        case K_META | 'n':
        case K_META | '#':
            show_numbers = !show_numbers;
            break;
        case K_UP:
        case CTRL('P'):
            move_vert(-1), keep_col = true;
            break;
        case K_DOWN:
        case CTRL('N'):
            move_vert(1), keep_col = true;
            break;
        case K_PGUP:
        case CTRL('Y'):
            top -= er;
            if (top < 0) top = 0;
            move_vert(-er), keep_col = true;
            break;
        case K_PGDN:
        case CTRL('V'):
            if (top + er < nlines) top += er;
            move_vert(er), keep_col = true;
            break;
        case K_LEFT:
        case CTRL('B'):
            if (cx > 0) cx = prev_char(&lines[cy], cx);
            else if (cy > 0) cy--, cx = lines[cy].len;
            break;
        case K_RIGHT:
        case CTRL('F'):
            if (cx < lines[cy].len) cx = next_char(&lines[cy], cx);
            else if (cy < nlines - 1) cy++, cx = 0;
            break;
        case K_HOME:
        case CTRL('A'): cx = 0; break;
        case K_END:
        case CTRL('E'): cx = lines[cy].len; break;
        case K_META | '\\': cy = 0, cx = 0; break;
        case K_META | '/': cy = nlines - 1, cx = lines[cy].len; break;
        case CTRL('H'):
            if (!editable()) break;
            if (cx > 0) {
                before_edit(G_BACKSPACE);
                delete_range(cy, prev_char(&lines[cy], cx), cy, cx);
            } else if (cy > 0) {
                before_edit(G_OTHER);
                int y = cy - 1;
                delete_range(y, lines[y].len, cy, 0);
            }
            break;
        case K_DEL:
        case CTRL('D'):
            if (!editable()) break;
            if (cx < lines[cy].len) {
                before_edit(G_DELETE);
                delete_range(cy, cx, cy, next_char(&lines[cy], cx));
            } else if (cy < nlines - 1) {
                before_edit(G_OTHER);
                delete_range(cy, cx, cy + 1, 0);
            }
            break;
        case '\r':
        case '\n':
            if (!editable()) break;
            before_edit(G_OTHER);
            insert_text("\n", 1);
            break;
        case 0x1B:
        case K_NONE:
        case K_INS:
            break;
        default:
            if (k == '\t' || (k >= 0x20 && k < 0x100)) {
                if (!editable()) break;
                char c = k;
                before_edit(G_TYPE);
                insert_text(&c, 1);
            } else if (k & K_META) {
                message("Unknown command");
            }
        }
        if (!keep_col) want_col = -1;
        if (!keep_chain) cut_chain = false;
        if (mark_set && (mark_y >= nlines || mark_x > lines[mark_y].len)) mark_set = false;
    }
}

static void usage(FILE *f) {
    fprintf(f, "Usage: nano [-l] [-v] [-x] [+LINE[,COLUMN]] [FILE]\n"
               "  -l, --linenumbers  show line numbers\n"
               "  -v, --view         view only, no changes\n"
               "  -x, --nohelp       hide the help lines\n"
               "  -V, --version      show the version\n"
               "Inside, ^G shows the keys (^ is Ctrl, M- is Alt).\n");
}

int main(int argc, char **argv) {
    const char *file = 0;
    long start_line = 0, start_col = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(a, "-V") || !strcmp(a, "--version")) {
            printf("exs nano %s\n", VERSION);
            return 0;
        } else if (!strcmp(a, "-l") || !strcmp(a, "--linenumbers")) {
            show_numbers = true;
        } else if (!strcmp(a, "-v") || !strcmp(a, "--view")) {
            view_only = true;
        } else if (!strcmp(a, "-x") || !strcmp(a, "--nohelp")) {
            no_help = true;
        } else if (a[0] == '+' && a[1]) {
            char *end;
            start_line = strtol(a + 1, &end, 10);
            if (*end == ',') start_col = strtol(end + 1, &end, 10);
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "nano: unknown option %s\n", a);
            usage(stderr);
            return 2;
        } else if (!file) {
            file = a;
        } else {
            fprintf(stderr, "nano: one file at a time\n");
            return 2;
        }
    }
    if (!isatty(0) || !isatty(1)) {
        fprintf(stderr, "nano: needs a terminal\n");
        return 1;
    }
    if (view_only) cur_keys = view_keys;
    if (file) open_file(file);
    else set_text("", 0);
    if (start_line) {
        cy = start_line < 0 ? nlines + start_line : start_line - 1;
        if (cy < 0) cy = 0;
        if (cy >= nlines) cy = nlines - 1;
        cx = start_col > 0 ? idx_of_col(&lines[cy], start_col - 1) : 0;
        center_on_cursor();
    }

    tcgetattr(0, &saved_tio);
    struct termios raw = saved_tio;
    cfmakeraw(&raw);
    tcsetattr(0, TCSAFLUSH, &raw);
    write(1, "\033[?1049h", 8);
    redraw_all = true;
    edit_loop();
    restore_terminal();
    return 0;
}
