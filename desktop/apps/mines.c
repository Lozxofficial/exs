// Mines: clear the field without stepping on a mine. A left click opens a
// cell (never a mine on the first one), a right click flags it, and a click
// on an open number whose mines are all flagged opens its neighbours. From
// the keyboard: the arrow keys move, Space or Enter opens, F flags.
#include <exs/input.h>
#include <exsui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAXW 30
#define MAXH 16
#define CELL 26

struct level {
    const char *name;
    int w, h, mines;
};
static const struct level levels[] = {{"Easy", 9, 9, 10}, {"Medium", 16, 16, 40}, {"Hard", 30, 16, 99}};

static int lv, W, H, M;
static bool mine[MAXH][MAXW], open_[MAXH][MAXW], flag[MAXH][MAXW];
static bool placed, over, won;
static int opened, flags, kx, ky;
static time_t started;
static int seconds;

static ui_window *win;
static ui_widget *board, *info, *level_buttons[3];

static int around(int x, int y) {
    int n = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int nx = x + dx, ny = y + dy;
            if ((dx || dy) && nx >= 0 && ny >= 0 && nx < W && ny < H) n += mine[ny][nx];
        }
    return n;
}

static void show_info(void) {
    char buf[96];
    if (won) snprintf(buf, sizeof(buf), "Cleared in %d s. Press N for a new game.", seconds);
    else if (over) snprintf(buf, sizeof(buf), "Boom. Press N to try again.");
    else snprintf(buf, sizeof(buf), "Mines left: %d    Time: %d s", M - flags, seconds);
    ui_label_set_text(info, buf);
}

static void new_game(void) {
    W = levels[lv].w, H = levels[lv].h, M = levels[lv].mines;
    memset(mine, 0, sizeof(mine));
    memset(open_, 0, sizeof(open_));
    memset(flag, 0, sizeof(flag));
    placed = over = won = false;
    opened = flags = seconds = 0;
    kx = W / 2, ky = H / 2;
    for (int i = 0; i < 3; i++) ui_button_set_primary(level_buttons[i], i == lv);
    ui_widget_set_min_size(board, W * CELL + 1, H * CELL + 1);
    ui_window_resize(win, W * CELL + 1 + 32, H * CELL + 1 + 120);
    show_info();
    ui_widget_redraw(board);
}

// Mines go anywhere but around the first cell opened.
static void place(int fx, int fy) {
    srand((unsigned)time(0) ^ (unsigned)(fx * 31 + fy));
    for (int n = 0; n < M;) {
        int x = rand() % W, y = rand() % H;
        if (mine[y][x] || (abs(x - fx) <= 1 && abs(y - fy) <= 1)) continue;
        mine[y][x] = true;
        n++;
    }
    placed = true;
    started = time(0);
}

static void finish(bool win_) {
    over = true;
    won = win_;
    printf("mines: %s\n", win_ ? "won" : "lost");
    fflush(stdout);
    show_info();
}

static void open_cell(int x, int y) {
    if (x < 0 || y < 0 || x >= W || y >= H || open_[y][x] || flag[y][x]) return;
    if (!placed) place(x, y);
    // breadth-first, so large empty areas don't recurse deeply
    static int queue[MAXW * MAXH];
    int head = 0, tail = 0;
    open_[y][x] = true;
    queue[tail++] = y * MAXW + x;
    while (head < tail) {
        int cx = queue[head] % MAXW, cy = queue[head] / MAXW;
        head++;
        opened++;
        if (mine[cy][cx]) {
            finish(false);
            return;
        }
        if (around(cx, cy)) continue;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                int nx = cx + dx, ny = cy + dy;
                if (nx < 0 || ny < 0 || nx >= W || ny >= H || open_[ny][nx] || flag[ny][nx]) continue;
                open_[ny][nx] = true;
                queue[tail++] = ny * MAXW + nx;
            }
    }
    if (opened == W * H - M) {
        for (int j = 0; j < H; j++)
            for (int i = 0; i < W; i++)
                if (mine[j][i] && !flag[j][i]) flag[j][i] = true, flags++;
        finish(true);
    }
}

// An open number with as many flags around it as mines: open the rest.
static void chord(int x, int y) {
    int f = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int nx = x + dx, ny = y + dy;
            if (nx >= 0 && ny >= 0 && nx < W && ny < H) f += flag[ny][nx];
        }
    if (f != around(x, y)) return;
    for (int dy = -1; dy <= 1 && !over; dy++)
        for (int dx = -1; dx <= 1 && !over; dx++) open_cell(x + dx, y + dy);
}

static void reveal(int x, int y) {
    if (over) return;
    if (open_[y][x]) chord(x, y);
    else open_cell(x, y);
    printf("mines: %d cells open\n", opened);
    fflush(stdout);
    show_info();
    ui_widget_redraw(board);
}

static void toggle_flag(int x, int y) {
    if (over || open_[y][x]) return;
    flag[y][x] = !flag[y][x];
    flags += flag[y][x] ? 1 : -1;
    show_info();
    ui_widget_redraw(board);
}

// --- the board ----------------------------------------------------------------------------

static void draw(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    static const uint32_t ink[] = {0, 0x2563EB, 0x059669, 0xDC2626, 0x7C3AED, 0xB45309, 0x0891B2, 0x1F2430, 0x6B7280};
    int bx = (width - W * CELL) / 2, by = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int px = bx + x * CELL, py = by + y * CELL;
            bool show_mine = mine[y][x] && (open_[y][x] || (over && !won && !flag[y][x]));
            if (open_[y][x] || show_mine) {
                gfx_fill(g, px, py, CELL, CELL, open_[y][x] && mine[y][x] ? HEX(0xFCA5A5) : HEX(0xF3F4F6));
            } else {
                gfx_round_gradient(g, px + 1, py + 1, CELL - 2, CELL - 2, 4, HEX(0xC7D2FE), HEX(0xA5B4FC));
            }
            gfx_outline(g, px, py, CELL + 1, CELL + 1, HEX(0xD1D5DB));
            if (show_mine) {
                gfx_circle_fill(g, px + CELL / 2, py + CELL / 2, 6, HEX(0x1F2430));
                gfx_fill(g, px + CELL / 2 - 9, py + CELL / 2, 18, 1, HEX(0x1F2430));
                gfx_fill(g, px + CELL / 2, py + CELL / 2 - 9, 1, 18, HEX(0x1F2430));
                gfx_fill(g, px + CELL / 2 - 3, py + CELL / 2 - 3, 2, 2, HEX(0xFFFFFF));
            } else if (flag[y][x]) {
                bool wrong = over && !won && !mine[y][x];
                gfx_fill(g, px + 9, py + 5, 2, 16, HEX(0x374151));
                for (int i = 0; i < 6; i++) gfx_fill(g, px + 11, py + 5 + i, 8 - i, 1, wrong ? HEX(0x6B7280) : HEX(0xEF4444));
                gfx_fill(g, px + 6, py + 20, 9, 2, HEX(0x374151));
            } else if (open_[y][x]) {
                int n = around(x, y);
                if (n) {
                    char s[2] = {(char)('0' + n), 0};
                    int tw = gfx_text_width(&ui_font_bold, s);
                    gfx_text(g, px + (CELL - tw) / 2, py + 18, &ui_font_bold, s, HEX(ink[n]));
                }
            }
            if (x == kx && y == ky && !over) gfx_round_outline(g, px + 1, py + 1, CELL - 1, CELL - 1, 4, UI_COLOR_ACCENT);
        }
}

static bool cell_at(ui_widget *w, int ex, int ey, int *x, int *y) {
    int bx = (ui_widget_width(w) - W * CELL) / 2;
    if (ex < bx || ey < 0) return false;
    *x = (ex - bx) / CELL, *y = ey / CELL;
    return *x < W && *y < H;
}

static bool event(ui_widget *w, const ui_event *e, void *data) {
    int x, y;
    if (e->type == UI_EVENT_MOUSE_DOWN && cell_at(w, e->x, e->y, &x, &y)) {
        ui_widget_focus(w);
        kx = x, ky = y;
        if (e->button == 1) reveal(x, y);
        else toggle_flag(x, y);
        return true;
    }
    if (e->type != UI_EVENT_KEY) return false;
    switch (e->key) {
    case KEY_LEFT: kx = (kx + W - 1) % W; break;
    case KEY_RIGHT: kx = (kx + 1) % W; break;
    case KEY_UP: ky = (ky + H - 1) % H; break;
    case KEY_DOWN: ky = (ky + 1) % H; break;
    case KEY_SPACE:
    case KEY_ENTER: reveal(kx, ky); return true;
    case KEY_F: toggle_flag(kx, ky); return true;
    case KEY_N: new_game(); return true;
    default: return false;
    }
    ui_widget_redraw(w);
    return true;
}

static void tick(void *data) {
    if (!placed || over) return;
    int s = (int)(time(0) - started);
    if (s != seconds) {
        seconds = s;
        show_info();
    }
}

static void level_clicked(ui_widget *w, void *data) {
    lv = (int)(long)data;
    new_game();
    ui_widget_focus(board);
}

static void new_clicked(ui_widget *w, void *data) {
    new_game();
    ui_widget_focus(board);
}

int main(void) {
    if (ui_init() < 0) return 1;
    win = ui_window_new("Mines", 9 * CELL + 33, 9 * CELL + 121, 0);
    ui_widget *root = ui_vbox(10, 16);
    ui_widget *top = ui_hbox(6, 0);
    for (long i = 0; i < 3; i++) {
        level_buttons[i] = ui_button(levels[i].name, level_clicked, (void *)i);
        ui_box_add(top, level_buttons[i], true);
    }
    ui_box_add(top, ui_button("New", new_clicked, 0), true);
    ui_box_add(root, top, false);
    board = ui_canvas(draw, event, 0);
    ui_canvas_set_focusable(board, true);
    ui_box_add(root, board, false);
    info = ui_label("");
    ui_label_set_color(info, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(root, info, false);
    ui_window_set_content(win, root);
    new_game();
    ui_timer_add(250, true, tick, 0);
    ui_window_show(win);
    ui_window_set_focus(win, board);
    printf("mines: ready\n");
    fflush(stdout);
    ui_run();
    return 0;
}
