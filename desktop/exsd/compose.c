// Drawing the screen: wallpaper, windows with their decorations, the
// taskbar, the launcher menu and the pointer. Only damaged rectangles are
// redrawn into the back buffer and copied to video memory.
#include "exsd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// --- theme ----------------------------------------------------------------------------

#define C_TITLE_TOP HEX(0xF4F5F8)
#define C_TITLE_BOTTOM HEX(0xE6E9EF)
#define C_TITLE_INACTIVE HEX(0xF5F6F8)
#define C_TITLE_TEXT HEX(0x1F2430)
#define C_TITLE_TEXT_INACTIVE HEX(0x8A92A0)
#define C_BORDER RGBA(20, 28, 45, 90)
#define C_BORDER_INACTIVE RGBA(20, 28, 45, 50)
#define C_WINDOW_BG HEX(0xF5F6F8)
#define C_ACCENT HEX(0x3B82F6)
#define C_TASKBAR RGBA(18, 22, 32, 232)
#define C_MENU_BG HEX(0xFFFFFF)

// --- damage ---------------------------------------------------------------------------

void damage(int x, int y, int w, int h) {
    struct gfx_rect r;
    if (!gfx_rect_intersect((struct gfx_rect){x, y, w, h}, (struct gfx_rect){0, 0, S.width, S.height}, &r)) return;
    for (int i = 0; i < S.ndamage; i++) { // absorbed by, or absorbing, an existing rectangle
        struct gfx_rect u = gfx_rect_union(S.damage[i], r);
        long area = (long)u.w * u.h, parts = (long)S.damage[i].w * S.damage[i].h + (long)r.w * r.h;
        if (area <= parts + parts / 4) {
            S.damage[i] = u;
            return;
        }
    }
    if (S.ndamage == MAX_DAMAGE) { // too many: merge everything
        for (int i = 1; i < S.ndamage; i++) S.damage[0] = gfx_rect_union(S.damage[0], S.damage[i]);
        S.ndamage = 1;
        S.damage[0] = gfx_rect_union(S.damage[0], r);
        return;
    }
    S.damage[S.ndamage++] = r;
}

void damage_all(void) { damage(0, 0, S.width, S.height); }

struct gfx_rect frame_rect(struct window *w) {
    struct gfx_rect c = {w->x, w->y, w->w, w->h};
    return (w->flags & WIN_DECORATED) ? layout_frame(c) : c;
}

struct gfx_rect window_bounds(struct window *w) {
    struct gfx_rect f = frame_rect(w);
    int s = (w->flags & (WIN_DECORATED | WIN_POPUP)) ? SHADOW : 0;
    return (struct gfx_rect){f.x - s, f.y - s, f.w + 2 * s, f.h + 2 * s};
}

void damage_window(struct window *w) {
    struct gfx_rect b = window_bounds(w);
    damage(b.x, b.y, b.w, b.h);
}

enum hit hit_test(struct window *w, int x, int y) {
    return layout_hit((struct gfx_rect){w->x, w->y, w->w, w->h}, w->flags, is_maximized(w), x, y);
}

// --- wallpaper ------------------------------------------------------------------------

static void make_wallpaper(void) {
    S.wallpaper = malloc((size_t)S.width * S.height * 4);
    struct gfx g;
    gfx_init(&g, S.wallpaper, S.width, S.height, S.width);
    // a diagonal blend from deep blue to violet, lit from the upper left
    for (int y = 0; y < S.height; y++) {
        uint32_t *row = &S.wallpaper[(long)y * S.width];
        for (int x = 0; x < S.width; x++) {
            int t = (x * 160 / S.width) + (y * 95 / S.height);
            uint32_t c = gfx_mix(HEX(0x17357A), HEX(0x4B2A86), t > 255 ? 255 : t);
            long dx = x - S.width / 5, dy = y - S.height / 6;
            long d = (dx * dx + dy * dy) / ((long)S.width * S.width / 900 + 1);
            int glow = d < 240 ? (240 - (int)d) / 6 : 0;
            row[x] = gfx_lighten(c, glow);
        }
    }
    // soft translucent rings
    int cx = S.width * 3 / 4, cy = S.height * 2 / 3;
    for (int i = 0; i < 4; i++) {
        int r = S.height / 5 + i * S.height / 9;
        gfx_round_outline(&g, cx - r, cy - r, 2 * r, 2 * r, r, RGBA(255, 255, 255, 18 - i * 3));
        gfx_round_outline(&g, cx - r + 1, cy - r + 1, 2 * r - 2, 2 * r - 2, r - 1, RGBA(255, 255, 255, 10 - i * 2));
    }
    const char *mark = "exs";
    int tw = gfx_text_width(&ui_font_large, mark);
    gfx_text(&g, S.width - tw - 28, S.height - TASKBAR_H - 24, &ui_font_large, mark, RGBA(255, 255, 255, 70));
}

// --- cursors --------------------------------------------------------------------------

struct cursor_shape {
    int hx, hy;
    const char *rows[20];
};

// 'X' pixels are drawn black with a white outline around the shape.
static const struct cursor_shape cursors[CURSOR_ALL] = {
    [CURSOR_ARROW] = {1, 1, {"X", "XX", "XXX", "XXXX", "XXXXX", "XXXXXX", "XXXXXXX", "XXXXXXXX", "XXXXXXXXX",
                             "XXXXXXXXXX", "XXXXXX", "XXX XXX", "XX  XXX", "X    XXX", "     XXX", "      X", 0}},
    [CURSOR_TEXT] = {3, 8, {"XXX XXX", "   X", "   X", "   X", "   X", "   X", "   X", "   X", "   X", "   X",
                            "   X", "   X", "   X", "   X", "   X", "XXX XXX", 0}},
    [CURSOR_HAND] = {1, 1, {"X", "XX", "XXX", "XXXX", "XXXXX", "XXXXXX", "XXXXXXX", "XXXXXXXX", "XXXXXXXXX",
                            "XXXXXXXXXX", "XXXXXX", "XXX XXX", "XX  XXX", "X    XXX", "     XXX", "      X", 0}},
    [CURSOR_RESIZE] = {6, 6, {"XXXXX", "XXXX", "XXX", "XX X", "X   X", "     X", "      X", "       X   X",
                              "        X XX", "         XXX", "        XXXX", "       XXXXX", 0}},
    [CURSOR_RESIZE_NWSE] = {6, 6, {"XXXXX", "XXXX", "XXX", "XX X", "X   X", "     X", "      X", "       X   X",
                                   "        X XX", "         XXX", "        XXXX", "       XXXXX", 0}},
    [CURSOR_RESIZE_NESW] = {5, 6, {"       XXXXX", "        XXXX", "         XXX", "        X XX", "       X   X",
                                   "      X", "     X", "X   X", "XX X", "XXX", "XXXX", "XXXXX", 0}},
    [CURSOR_RESIZE_H] = {6, 3, {"   X     X", "  XX     XX", " XXXXXXXXXXX", "XXXXXXXXXXXXX", " XXXXXXXXXXX",
                                "  XX     XX", "   X     X", 0}},
    [CURSOR_RESIZE_V] = {3, 6, {"   X", "  XXX", " XXXXX", "XXXXXXX", "  XXX", "  XXX", "  XXX", "  XXX", "  XXX",
                                "XXXXXXX", " XXXXX", "  XXX", "   X", 0}},
    [CURSOR_MOVE] = {6, 6, {"      X", "     XXX", "    XXXXX", "      X", "  X   X   X", " XX   X   XX",
                            "XXXXXXXXXXXXX", " XX   X   XX", "  X   X   X", "      X", "    XXXXX", "     XXX",
                            "      X", 0}},
    [CURSOR_WAIT] = {1, 1, {"X", "XX", "XXX", "XXXX", "XXXXX", "XXXXXX", "XXXXXXX", "XXXXXXXX", "XXXXXXXXX",
                            "XXXXXXXXXX", "XXXXXX", "XXX XXX", "XX  XXX", "X    XXX", "     XXX", "      X", 0}},
};

static bool shape_px(const struct cursor_shape *c, int x, int y) {
    if (y < 0 || x < 0 || y >= 20 || !c->rows[y]) return false;
    return x < (int)strlen(c->rows[y]) && c->rows[y][x] == 'X';
}

static struct gfx_rect cursor_bounds(void) {
    const struct cursor_shape *c = &cursors[S.cursor];
    return (struct gfx_rect){S.px - c->hx - 1, S.py - c->hy - 1, 16, 22};
}

static void draw_cursor(struct gfx *g) {
    const struct cursor_shape *c = &cursors[S.cursor];
    int ox = S.px - c->hx, oy = S.py - c->hy;
    for (int y = -1; y < 21; y++)
        for (int x = -1; x < 15; x++) {
            bool in = shape_px(c, x, y);
            bool edge = !in && (shape_px(c, x - 1, y) || shape_px(c, x + 1, y) || shape_px(c, x, y - 1) ||
                                shape_px(c, x, y + 1));
            if (in) gfx_fill(g, ox + x, oy + y, 1, 1, HEX(0x101010));
            else if (edge) gfx_fill(g, ox + x, oy + y, 1, 1, HEX(0xFFFFFF));
        }
}

// --- windows --------------------------------------------------------------------------

static void draw_title_button(struct gfx *g, struct window *w, enum hit kind, int x, int y, bool active) {
    bool hover = S.deco_hover == w && S.deco_hit == kind;
    uint32_t ink = active ? HEX(0x3A4150) : HEX(0x9AA1AE);
    if (hover) {
        if (kind == HIT_CLOSE) {
            gfx_fill(g, x, y, BTN_W, TITLE_H, HEX(0xE5484D));
            ink = HEX(0xFFFFFF);
        } else {
            gfx_fill(g, x, y, BTN_W, TITLE_H, RGBA(0, 0, 0, 18));
        }
    }
    int cx = x + BTN_W / 2, cy = y + TITLE_H / 2;
    switch (kind) {
    case HIT_CLOSE:
        for (int i = -4; i <= 4; i++) {
            gfx_fill(g, cx + i, cy + i, 1, 1, ink);
            gfx_fill(g, cx + i, cy - i, 1, 1, ink);
            gfx_fill(g, cx + i + 1, cy + i, 1, 1, WITH_ALPHA(ink, 90));
            gfx_fill(g, cx + i + 1, cy - i, 1, 1, WITH_ALPHA(ink, 90));
        }
        break;
    case HIT_MAXIMIZE:
        if (is_maximized(w)) {
            gfx_outline(g, cx - 4, cy - 2, 7, 7, ink);
            gfx_hline(g, cx - 2, cy - 4, 7, ink);
            gfx_vline(g, cx + 4, cy - 4, 7, ink);
        } else {
            gfx_outline(g, cx - 5, cy - 5, 10, 10, ink);
        }
        break;
    case HIT_MINIMIZE: gfx_hline(g, cx - 5, cy, 10, ink); break;
    default: break;
    }
}

static void draw_window(struct gfx *g, struct window *w) {
    bool active = S.focus == w;
    struct gfx_rect f = frame_rect(w);
    if (w->flags & WIN_DECORATED) {
        gfx_shadow(g, f.x, f.y, f.w, f.h, 9, active ? 12 : 8, active ? 70 : 45);
        // border: rounded top, square bottom
        uint32_t border = active ? C_BORDER : C_BORDER_INACTIVE;
        gfx_round_outline(g, f.x, f.y, f.w, TITLE_H + 12, 9, border);
        gfx_vline(g, f.x, f.y + 10, f.h - 10, border);
        gfx_vline(g, f.x + f.w - 1, f.y + 10, f.h - 10, border);
        gfx_hline(g, f.x, f.y + f.h - 1, f.w, border);
        // title bar
        struct gfx_rect old = gfx_push_clip(g, f.x + 1, f.y + 1, f.w - 2, TITLE_H);
        if (active) gfx_round_gradient(g, f.x + 1, f.y + 1, f.w - 2, TITLE_H + 10, 8, C_TITLE_TOP, C_TITLE_BOTTOM);
        else gfx_round_fill(g, f.x + 1, f.y + 1, f.w - 2, TITLE_H + 10, 8, C_TITLE_INACTIVE);
        int nbtn = (w->flags & WIN_RESIZABLE) ? 3 : 2;
        int bx = f.x + f.w - BORDER - BTN_W;
        draw_title_button(g, w, HIT_CLOSE, bx, f.y + 1, active);
        if (w->flags & WIN_RESIZABLE) draw_title_button(g, w, HIT_MAXIMIZE, bx - BTN_W, f.y + 1, active);
        draw_title_button(g, w, HIT_MINIMIZE, bx - (nbtn - 1) * BTN_W, f.y + 1, active);
        int base = f.y + 1 + (TITLE_H + ui_font_bold.ascent - ui_font_bold.descent) / 2;
        gfx_text_fit(g, f.x + 14, base, &ui_font_bold, w->title, f.w - 28 - nbtn * BTN_W,
                     active ? C_TITLE_TEXT : C_TITLE_TEXT_INACTIVE);
        gfx_set_clip(g, old);
        gfx_hline(g, f.x + 1, w->y - 1, f.w - 2, active ? RGBA(0, 0, 0, 30) : RGBA(0, 0, 0, 16));
    } else if (w->flags & WIN_POPUP) {
        gfx_shadow(g, w->x, w->y, w->w, w->h, 8, 10, 60);
    }
    // contents (what the client has drawn so far; padded while a resize is in flight)
    struct gfx_rect old = gfx_push_clip(g, w->x, w->y, w->w, w->h);
    if (w->buf) {
        int bw = w->bw < w->w ? w->bw : w->w, bh = w->bh < w->h ? w->bh : w->h;
        gfx_blit(g, w->x, w->y, w->buf, bw, bh, w->bw, w->flags & WIN_TRANSPARENT);
        if (bw < w->w) gfx_fill(g, w->x + bw, w->y, w->w - bw, w->h, C_WINDOW_BG);
        if (bh < w->h) gfx_fill(g, w->x, w->y + bh, bw, w->h - bh, C_WINDOW_BG);
    } else {
        gfx_fill(g, w->x, w->y, w->w, w->h, C_WINDOW_BG);
    }
    gfx_set_clip(g, old);
}

// --- taskbar --------------------------------------------------------------------------

#define TB_MAX 32
static struct window *tb_windows[TB_MAX];
static struct gfx_rect tb_rects[TB_MAX];
static int tb_count;

struct gfx_rect taskbar_rect(void) { return (struct gfx_rect){0, S.height - TASKBAR_H, S.width, TASKBAR_H}; }

static struct gfx_rect start_rect(void) { return (struct gfx_rect){6, S.height - TASKBAR_H + 5, 76, TASKBAR_H - 10}; }

bool start_button_at(int x, int y) { return gfx_rect_contains(start_rect(), x, y); }

void taskbar_layout(void) {
    tb_count = 0;
    for (struct window *w = S.windows; w; w = w->next)
        if (w->visible && !(w->flags & (WIN_POPUP | WIN_NO_TASKBAR)) && tb_count < TB_MAX) tb_windows[tb_count++] = w;
    for (int i = 1; i < tb_count; i++) // creation order
        for (int j = i; j > 0 && tb_windows[j - 1]->seq > tb_windows[j]->seq; j--) {
            struct window *t = tb_windows[j];
            tb_windows[j] = tb_windows[j - 1];
            tb_windows[j - 1] = t;
        }
    int x0 = 92, avail = S.width - x0 - 190;
    int bw = tb_count ? avail / tb_count : 0;
    if (bw > 210) bw = 210;
    for (int i = 0; i < tb_count; i++)
        tb_rects[i] = (struct gfx_rect){x0 + i * (bw + 4), S.height - TASKBAR_H + 5, bw, TASKBAR_H - 10};
}

int taskbar_button_at(int x, int y, struct window **out) {
    for (int i = 0; i < tb_count; i++)
        if (gfx_rect_contains(tb_rects[i], x, y)) {
            *out = tb_windows[i];
            return i;
        }
    return -1;
}

bool update_clock(void) {
    time_t t = time(0);
    struct tm tm;
    localtime_r(&t, &tm);
    char buf[32];
    strftime(buf, sizeof(buf), "%a %d %b  %H:%M", &tm);
    if (!strcmp(buf, S.clock)) return false;
    strcpy(S.clock, buf);
    return true;
}

static void draw_logo(struct gfx *g, int x, int y, int size) {
    gfx_round_gradient(g, x, y, size, size, size / 4, HEX(0x60A5FA), HEX(0x7C3AED));
    int base = y + (size + ui_font_bold.ascent - ui_font_bold.descent) / 2;
    int tw = gfx_text_width(&ui_font_bold, "e");
    gfx_text(g, x + (size - tw) / 2, base, &ui_font_bold, "e", HEX(0xFFFFFF));
}

static void draw_taskbar(struct gfx *g) {
    struct gfx_rect tb = taskbar_rect();
    gfx_fill(g, tb.x, tb.y, tb.w, tb.h, C_TASKBAR);
    gfx_hline(g, tb.x, tb.y, tb.w, RGBA(255, 255, 255, 24));
    struct gfx_rect sr = start_rect();
    if (S.start_hover || S.menu_open) gfx_round_fill(g, sr.x, sr.y, sr.w, sr.h, 7, RGBA(255, 255, 255, S.menu_open ? 46 : 28));
    draw_logo(g, sr.x + 6, sr.y + (sr.h - 22) / 2, 22);
    int base = sr.y + (sr.h + ui_font_bold.ascent - ui_font_bold.descent) / 2;
    gfx_text(g, sr.x + 36, base, &ui_font_bold, "exs", HEX(0xFFFFFF));

    for (int i = 0; i < tb_count; i++) {
        struct window *w = tb_windows[i];
        struct gfx_rect r = tb_rects[i];
        bool active = w == S.focus && !w->minimized;
        unsigned a = active ? 40 : S.taskbar_hover == i ? 26 : 12;
        gfx_round_fill(g, r.x, r.y, r.w, r.h, 7, RGBA(255, 255, 255, a));
        if (active) gfx_round_fill(g, r.x + r.w / 2 - 12, r.y + r.h - 3, 24, 3, 1, C_ACCENT);
        gfx_text_fit(g, r.x + 12, base, &ui_font_regular, w->title, r.w - 24,
                     w->minimized ? HEX(0x9AA3B5) : HEX(0xF2F4F8));
    }
    int cw = gfx_text_width(&ui_font_regular, S.clock);
    gfx_text(g, S.width - cw - 16, base, &ui_font_regular, S.clock, HEX(0xF2F4F8));
}

// --- launcher menu --------------------------------------------------------------------

#define MENU_MAX 24
static char menu_names[MENU_MAX][48], menu_cmds[MENU_MAX][160];
static int menu_n;
#define MENU_ITEM_H 38
#define MENU_HEAD_H 54

void menu_load(void) {
    menu_n = 0;
    FILE *f = fopen("/etc/desktop/apps", "r");
    char line[256];
    while (f && fgets(line, sizeof(line), f) && menu_n < MENU_MAX - 1) {
        line[strcspn(line, "\n")] = 0;
        char *bar = strchr(line, '|');
        if (line[0] == '#' || !bar) continue;
        *bar = 0;
        snprintf(menu_names[menu_n], sizeof(menu_names[0]), "%s", line);
        snprintf(menu_cmds[menu_n], sizeof(menu_cmds[0]), "%s", bar + 1);
        menu_n++;
    }
    if (f) fclose(f);
    strcpy(menu_names[menu_n], "Log out");
    menu_cmds[menu_n][0] = 0; // special: quit
    menu_n++;
}

int menu_count(void) { return menu_n; }
const char *menu_command(int i) { return menu_cmds[i]; }

struct gfx_rect menu_rect(void) {
    int h = MENU_HEAD_H + menu_n * MENU_ITEM_H + 10;
    return (struct gfx_rect){6, S.height - TASKBAR_H - h - 6, 280, h};
}

int menu_item_at(int x, int y) {
    struct gfx_rect m = menu_rect();
    if (!gfx_rect_contains(m, x, y)) return -2; // outside
    int i = (y - m.y - MENU_HEAD_H) / MENU_ITEM_H;
    return y < m.y + MENU_HEAD_H || i >= menu_n ? -1 : i;
}

static void draw_menu(struct gfx *g) {
    struct gfx_rect m = menu_rect();
    gfx_shadow(g, m.x, m.y, m.w, m.h, 12, 14, 80);
    gfx_round_fill(g, m.x, m.y, m.w, m.h, 12, C_MENU_BG);
    gfx_round_outline(g, m.x, m.y, m.w, m.h, 12, RGBA(0, 0, 0, 30));
    draw_logo(g, m.x + 16, m.y + 14, 28);
    gfx_text(g, m.x + 54, m.y + 26, &ui_font_bold, "exs", HEX(0x1F2430));
    gfx_text(g, m.x + 54, m.y + 42, &ui_font_small, "Applications", HEX(0x7A8292));
    for (int i = 0; i < menu_n; i++) {
        int y = m.y + MENU_HEAD_H + i * MENU_ITEM_H;
        bool quit = !menu_cmds[i][0];
        if (quit) gfx_hline(g, m.x + 14, y - 1, m.w - 28, RGBA(0, 0, 0, 22));
        if (S.menu_hover == i) gfx_round_fill(g, m.x + 6, y + 2, m.w - 12, MENU_ITEM_H - 4, 7, HEX(0xEAF1FE));
        static const uint32_t tints[] = {0x3B82F6, 0x10B981, 0xF59E0B, 0xEF4444, 0x8B5CF6, 0x06B6D4, 0xEC4899};
        uint32_t tint = quit ? 0x6B7280 : tints[i % 7];
        gfx_round_fill(g, m.x + 16, y + 8, 22, 22, 6, HEX(tint));
        char letter[2] = {menu_names[i][0], 0};
        int lw = gfx_text_width(&ui_font_bold, letter);
        gfx_text(g, m.x + 27 - lw / 2, y + 24, &ui_font_bold, letter, HEX(0xFFFFFF));
        gfx_text(g, m.x + 50, y + 24, &ui_font_regular, menu_names[i], HEX(0x1F2430));
    }
}

// --- snap preview ---------------------------------------------------------------------

// The frame a window being moved will fill if it is let go now (empty if none).
struct gfx_rect snap_preview_rect(void) {
    if (!S.drag || S.drag_kind != HIT_TITLE || S.snap_preview == SNAP_NONE) return (struct gfx_rect){0, 0, 0, 0};
    return layout_frame(layout_snap_rect(S.snap_preview, S.width, S.height));
}

static void draw_snap_preview(struct gfx *g) {
    struct gfx_rect r = snap_preview_rect();
    if (r.w <= 16 || r.h <= 16) return;
    gfx_round_fill(g, r.x + 8, r.y + 8, r.w - 16, r.h - 16, 12, RGBA(59, 130, 246, 60));
    gfx_round_outline(g, r.x + 8, r.y + 8, r.w - 16, r.h - 16, 12, RGBA(191, 219, 254, 210));
}

// --- Alt+Tab switcher -----------------------------------------------------------------

#define SW_CARD_W 184
#define SW_CARD_H 148
#define SW_THUMB_H 100
#define SW_GAP 10
#define SW_PAD 16

static int switcher_cols(void) {
    int fit = (S.width - 80 - 2 * SW_PAD + SW_GAP) / (SW_CARD_W + SW_GAP);
    if (fit < 1) fit = 1;
    return S.switcher_n < fit ? S.switcher_n : fit;
}

struct gfx_rect switcher_rect(void) {
    int cols = switcher_cols(), rows = cols ? (S.switcher_n + cols - 1) / cols : 0;
    int w = 2 * SW_PAD + cols * SW_CARD_W + (cols - 1) * SW_GAP;
    int h = 2 * SW_PAD + rows * SW_CARD_H + (rows - 1) * SW_GAP;
    return (struct gfx_rect){(S.width - w) / 2, (S.height - TASKBAR_H - h) / 2, w, h};
}

// The window's pixels scaled down into box, keeping their proportions.
static void draw_thumbnail(struct gfx *g, struct window *w, struct gfx_rect box) {
    if (!w->buf || w->bw <= 0 || w->bh <= 0) {
        gfx_round_fill(g, box.x, box.y, box.w, box.h, 4, C_WINDOW_BG);
        return;
    }
    int tw = box.w, th = (int)((long)w->bh * box.w / w->bw);
    if (th > box.h) th = box.h, tw = (int)((long)w->bw * box.h / w->bh);
    if (tw < 1 || th < 1) return;
    int ox = box.x + (box.w - tw) / 2, oy = box.y + (box.h - th) / 2;
    gfx_shadow(g, ox, oy, tw, th, 4, 4, 50);
    struct gfx_rect c;
    if (!gfx_rect_intersect((struct gfx_rect){ox, oy, tw, th}, g->clip, &c)) return;
    for (int y = c.y; y < c.y + c.h; y++) {
        const uint32_t *src = &w->buf[(long)((y - oy) * w->bh / th) * w->bw];
        uint32_t *dst = &g->px[(long)y * g->stride];
        for (int x = c.x; x < c.x + c.w; x++) dst[x] = src[(long)(x - ox) * w->bw / tw] | 0xFF000000u;
    }
}

static void draw_switcher(struct gfx *g) {
    struct gfx_rect p = switcher_rect();
    gfx_shadow(g, p.x, p.y, p.w, p.h, 14, 14, 110);
    gfx_round_fill(g, p.x, p.y, p.w, p.h, 14, RGBA(48, 55, 74, 244));
    gfx_round_outline(g, p.x, p.y, p.w, p.h, 14, RGBA(255, 255, 255, 64));
    int cols = switcher_cols();
    for (int i = 0; i < S.switcher_n; i++) {
        struct window *w = S.switcher[i];
        int cx = p.x + SW_PAD + (i % cols) * (SW_CARD_W + SW_GAP);
        int cy = p.y + SW_PAD + (i / cols) * (SW_CARD_H + SW_GAP);
        if (i == S.switcher_sel) {
            gfx_round_fill(g, cx, cy, SW_CARD_W, SW_CARD_H, 10, RGBA(59, 130, 246, 70));
            gfx_round_outline(g, cx, cy, SW_CARD_W, SW_CARD_H, 10, HEX(0x60A5FA));
        }
        draw_thumbnail(g, w, (struct gfx_rect){cx + 8, cy + 8, SW_CARD_W - 16, SW_THUMB_H});
        int base = cy + 8 + SW_THUMB_H + 24;
        int tw = gfx_text_width(&ui_font_regular, w->title);
        int maxw = SW_CARD_W - 20, x = tw < maxw ? cx + (SW_CARD_W - tw) / 2 : cx + 10;
        gfx_text_fit(g, x, base, &ui_font_regular, w->title, maxw, w->minimized ? HEX(0x9AA3B5) : HEX(0xF2F4F8));
    }
}

// --- composition ----------------------------------------------------------------------

static void draw_scene(struct gfx_rect r) {
    struct gfx *g = &S.screen;
    gfx_set_clip(g, r);
    gfx_blit(g, 0, 0, S.wallpaper, S.width, S.height, S.width, false);
    struct gfx_rect x, preview = snap_preview_rect();
    for (struct window *w = S.windows; w; w = w->next) {
        if (w == S.drag && preview.w && gfx_rect_intersect(preview, r, &x)) draw_snap_preview(g); // under the window moved
        if (!w->visible || w->minimized) continue;
        struct gfx_rect b = window_bounds(w);
        if (gfx_rect_intersect(b, r, &x)) draw_window(g, w);
    }
    struct gfx_rect tb = taskbar_rect();
    if (gfx_rect_intersect(tb, r, &x)) draw_taskbar(g);
    if (S.menu_open) {
        struct gfx_rect m = menu_rect();
        m = (struct gfx_rect){m.x - SHADOW, m.y - SHADOW, m.w + 2 * SHADOW, m.h + 2 * SHADOW};
        if (gfx_rect_intersect(m, r, &x)) draw_menu(g);
    }
    if (S.switcher_open) {
        struct gfx_rect sw = switcher_rect();
        sw = (struct gfx_rect){sw.x - SHADOW, sw.y - SHADOW, sw.w + 2 * SHADOW, sw.h + 2 * SHADOW};
        if (gfx_rect_intersect(sw, r, &x)) draw_switcher(g);
    }
    if (gfx_rect_intersect(cursor_bounds(), r, &x)) draw_cursor(g);
    gfx_set_clip(g, (struct gfx_rect){0, 0, S.width, S.height});
}

static void present(struct gfx_rect r) {
    for (int y = r.y; y < r.y + r.h; y++) {
        uint32_t *src = &S.screen.px[(long)y * S.width + r.x];
        uint32_t *dst = &S.fb[(long)y * S.fb_pitch + r.x];
        if (S.fb_rgb_native) {
            memcpy(dst, src, r.w * 4);
        } else {
            for (int x = 0; x < r.w; x++) {
                uint32_t c = src[x];
                dst[x] = ((c >> 16 & 0xFF) << S.fb_shift[0]) | ((c >> 8 & 0xFF) << S.fb_shift[1]) |
                         ((c & 0xFF) << S.fb_shift[2]);
            }
        }
    }
}

void compose(void) {
    struct gfx_rect cb = cursor_bounds();
    if (cb.x != S.cursor_rect.x || cb.y != S.cursor_rect.y || cb.w != S.cursor_rect.w) {
        damage(S.cursor_rect.x, S.cursor_rect.y, S.cursor_rect.w, S.cursor_rect.h);
        damage(cb.x, cb.y, cb.w, cb.h);
        S.cursor_rect = cb;
    }
    if (!S.ndamage) return;
    taskbar_layout();
    for (int i = 0; i < S.ndamage; i++) draw_scene(S.damage[i]);
    for (int i = 0; i < S.ndamage; i++) present(S.damage[i]);
    S.ndamage = 0;
}

void compose_init(void) {
    make_wallpaper();
    update_clock();
    menu_load();
    S.taskbar_hover = -1;
    S.menu_hover = -1;
    S.cursor_rect = cursor_bounds();
    damage_all();
}
