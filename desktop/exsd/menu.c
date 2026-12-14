// The launcher menu: its entries come from the built-in apps' list
// (/apps/.list), then /etc/desktop/apps and the files packages install in
// /usr/share/desktop/apps.d (same format), leaving out apps whose program is
// not installed and apps named like an earlier one, so that nothing replaces
// a built-in app. A search box filters them as you
// type; the arrow keys, Page Up/Down, Home and End move the highlight, Enter
// or a click starts the app, and the Run row runs what was typed. The model
// (matching, rows, scrolling) is in launcher.c.
#include "exsd.h"
#include <dirent.h>
#include <exs/input.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MENU_W 380
#define MENU_HEAD 60 // the search box
#define MENU_FOOT 48 // host name, Restart, Shut down and Log out

static struct launcher_app apps[LAUNCHER_MAX_APPS];
static int napps;
static struct launcher_row rows[LAUNCHER_MAX_ROWS];
static int nrows;
static int recent[LAUNCHER_RECENT], nrecent; // kept while the desktop runs
static char query[LAUNCHER_QUERY_MAX];
static int sel = -1, top, list_h;
static char host[64];
static char launch_cmd[LAUNCHER_QUERY_MAX > 160 ? LAUNCHER_QUERY_MAX : 160];

// Whether the program a command starts is installed: a path, or a name in /apps, /bin or /usr/bin.
static bool installed(const char *cmd) {
    char prog[160], path[200];
    int n = (int)strcspn(cmd, " \t");
    if (n >= (int)sizeof(prog)) return true;
    memcpy(prog, cmd, n);
    prog[n] = 0;
    if (strchr(prog, '/')) return access(prog, X_OK) == 0;
    snprintf(path, sizeof(path), APPS_DIR "/%s", prog);
    if (access(path, X_OK) == 0) return true;
    snprintf(path, sizeof(path), "/bin/%s", prog);
    if (access(path, X_OK) == 0) return true;
    snprintf(path, sizeof(path), "/usr/bin/%s", prog);
    return access(path, X_OK) == 0;
}

static void load_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f) && napps < LAUNCHER_MAX_APPS) {
        struct launcher_app *a = &apps[napps];
        if (!launcher_parse(line, a) || !installed(a->command)) continue;
        bool dup = false;
        for (int i = 0; i < napps && !dup; i++) dup = !strcmp(apps[i].name, a->name);
        if (!dup) napps++;
    }
    fclose(f);
}

static void rebuild(void) {
    nrows = launcher_rows(apps, napps, query, recent, nrecent, rows, LAUNCHER_MAX_ROWS);
    sel = launcher_move(rows, nrows, -1, 1);
    top = launcher_scroll(rows, nrows, 0, sel, list_h);
}

void menu_load(void) {
    napps = 0;
    load_file(APPS_LIST);
    load_file("/etc/desktop/apps");
    DIR *d = opendir("/usr/share/desktop/apps.d");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[300];
        snprintf(path, sizeof(path), "/usr/share/desktop/apps.d/%s", e->d_name);
        load_file(path);
    }
    if (d) closedir(d);
    if (gethostname(host, sizeof(host)) < 0 || !host[0]) strcpy(host, "exs");
    query[0] = 0;
    // as tall as the whole list, within the screen
    nrows = launcher_rows(apps, napps, query, recent, nrecent, rows, LAUNCHER_MAX_ROWS);
    int most = S.height - TASKBAR_H - 12 - MENU_HEAD - MENU_FOOT - 24;
    list_h = launcher_rows_height(rows, 0, nrows);
    if (list_h > most) list_h = most;
    if (list_h < 3 * LAUNCHER_ROW_H) list_h = 3 * LAUNCHER_ROW_H;
    rebuild();
}

struct gfx_rect menu_rect(void) {
    int h = MENU_HEAD + list_h + MENU_FOOT;
    return (struct gfx_rect){6, S.height - TASKBAR_H - h - 6, MENU_W, h};
}

void menu_damage(void) {
    struct gfx_rect m = menu_rect();
    damage(m.x - SHADOW, m.y - SHADOW, m.w + 2 * SHADOW, m.h + 2 * SHADOW);
}

// The footer's buttons, from the right.
static const struct {
    int id, w;
    const char *label;
} foot_buttons[] = {{MENU_LOGOUT, 74, "Log out"}, {MENU_SHUTDOWN, 86, "Shut down"}, {MENU_RESTART, 70, "Restart"}};
#define NFOOT (int)(sizeof(foot_buttons) / sizeof(foot_buttons[0]))

static struct gfx_rect foot_rect(int i) {
    struct gfx_rect m = menu_rect();
    int x = m.x + m.w - 12;
    for (int j = 0; j <= i; j++) x -= foot_buttons[j].w + (j ? 4 : 0);
    return (struct gfx_rect){x, m.y + m.h - MENU_FOOT + 8, foot_buttons[i].w, MENU_FOOT - 16};
}

int menu_item_at(int x, int y) {
    struct gfx_rect m = menu_rect();
    if (!gfx_rect_contains(m, x, y)) return MENU_OUTSIDE;
    for (int i = 0; i < NFOOT; i++)
        if (gfx_rect_contains(foot_rect(i), x, y)) return foot_buttons[i].id;
    int ry = m.y + MENU_HEAD;
    if (y < ry || y >= ry + list_h) return MENU_NOTHING;
    for (int i = top; i < nrows; i++) {
        int h = launcher_rows_height(rows, i, i + 1);
        if (y < ry + h) return launcher_selectable(rows, nrows, i) ? i : MENU_NOTHING;
        ry += h;
    }
    return MENU_NOTHING;
}

void menu_point(int row) {
    if (row < 0 || row == sel) return;
    sel = row;
    menu_damage();
}

int menu_selected(void) { return sel; }

const char *menu_activate(int row) {
    if (!launcher_selectable(rows, nrows, row)) return 0;
    if (rows[row].kind == LAUNCHER_RUN) {
        if (!query[0]) return 0;
        snprintf(launch_cmd, sizeof(launch_cmd), "%s", query);
        return launch_cmd;
    }
    int app = rows[row].app;
    snprintf(launch_cmd, sizeof(launch_cmd), "%s", apps[app].command);
    nrecent = launcher_remember(recent, nrecent, app);
    return launch_cmd;
}

bool menu_clear_query(void) {
    if (!query[0]) return false;
    query[0] = 0;
    rebuild();
    menu_damage();
    return true;
}

void menu_key(int code, int ch) {
    int page = list_h / LAUNCHER_ROW_H - 1;
    if (page < 1) page = 1;
    int to = sel;
    switch (code) {
    case KEY_UP: to = launcher_move(rows, nrows, sel, -1); break;
    case KEY_DOWN: to = launcher_move(rows, nrows, sel, 1); break;
    case KEY_PAGEUP: to = launcher_move(rows, nrows, sel, -page); break;
    case KEY_PAGEDOWN: to = launcher_move(rows, nrows, sel, page); break;
    case KEY_HOME: to = launcher_move(rows, nrows, sel, -nrows); break;
    case KEY_END: to = launcher_move(rows, nrows, sel, nrows); break;
    default:
        if (launcher_edit(query, sizeof(query), code, ch)) {
            rebuild();
            menu_damage();
        }
        return;
    }
    if (to != sel) {
        sel = to;
        top = launcher_scroll(rows, nrows, top, sel, list_h);
        menu_damage();
    }
}

void menu_scroll(int notches) {
    int t = top;
    for (int i = 0; i < (notches < 0 ? -notches : notches) * 2; i++) t += notches < 0 ? -1 : 1;
    t = launcher_scroll(rows, nrows, t, -1, list_h);
    if (t != top) {
        top = t;
        menu_damage();
    }
}

// --- drawing ----------------------------------------------------------------------------

static void draw_search(struct gfx *g, struct gfx_rect m) {
    int x = m.x + 12, y = m.y + 12, w = m.w - 24, h = 36;
    gfx_round_fill(g, x, y, w, h, 9, HEX(0xF1F4F9));
    gfx_round_outline(g, x, y, w, h, 9, gfx_mix(HEX(0xFFFFFF), C_ACCENT, 150));
    // a magnifying glass
    int cx = x + 18, cy = y + 16;
    gfx_circle_fill(g, cx, cy, 6, HEX(0x7A8292));
    gfx_circle_fill(g, cx, cy, 4, HEX(0xF1F4F9));
    for (int i = 0; i < 5; i++) gfx_fill(g, cx + 4 + i, cy + 4 + i, 2, 2, HEX(0x7A8292));
    int base = y + (h + ui_font_regular.ascent - ui_font_regular.descent) / 2;
    int tx = x + 34, maxw = w - 46;
    if (!query[0]) {
        gfx_text(g, tx, base, &ui_font_regular, "Search apps, or type a command", HEX(0x9AA3B5));
        gfx_vline(g, tx - 1, y + 9, h - 18, C_ACCENT);
        return;
    }
    // the end of the text stays in view
    const char *s = query;
    while (*s && gfx_text_width(&ui_font_regular, s) > maxw) s++;
    int end = gfx_text(g, tx, base, &ui_font_regular, s, HEX(0x1F2430));
    gfx_vline(g, end + 1, y + 9, h - 18, C_ACCENT);
}

static void draw_icon(struct gfx *g, int x, int y, const char *name, uint32_t tint) {
    gfx_round_fill(g, x, y, 30, 30, 8, HEX(tint));
    char letter[2] = {name[0], 0};
    if (letter[0] >= 'a' && letter[0] <= 'z') letter[0] -= 32;
    int lw = gfx_text_width(&ui_font_bold, letter);
    gfx_text(g, x + 15 - lw / 2, y + 21, &ui_font_bold, letter, HEX(0xFFFFFF));
}

static uint32_t tint_of(const char *name) {
    static const uint32_t tints[] = {0x3B82F6, 0x10B981, 0xF59E0B, 0xEF4444, 0x8B5CF6, 0x06B6D4, 0xEC4899, 0x6366F1};
    unsigned h = 0;
    for (const char *p = name; *p; p++) h = h * 31 + (unsigned char)*p;
    return tints[h % 8];
}

static void draw_rows(struct gfx *g, struct gfx_rect m) {
    int ly = m.y + MENU_HEAD;
    struct gfx_rect old = gfx_push_clip(g, m.x, ly, m.w, list_h);
    int y = ly;
    for (int i = top; i < nrows && y < ly + list_h; i++) {
        const struct launcher_row *r = &rows[i];
        if (r->kind == LAUNCHER_HEADING) {
            const char *t = r->app < 0 ? "Recent" : apps[r->app].category;
            gfx_text(g, m.x + 18, y + 20, &ui_font_small, t, HEX(0x7A8292));
            y += LAUNCHER_HEAD_H;
            continue;
        }
        if (i == sel) gfx_round_fill(g, m.x + 8, y + 2, m.w - 16, LAUNCHER_ROW_H - 4, 8, gfx_mix(HEX(0xFFFFFF), C_ACCENT, 26));
        const char *name, *detail;
        char run[LAUNCHER_QUERY_MAX + 8];
        if (r->kind == LAUNCHER_RUN) {
            snprintf(run, sizeof(run), "Run \"%s\"", query);
            name = run;
            detail = "Start it as a command";
            draw_icon(g, m.x + 16, y + 7, ">", 0x4B5563);
        } else {
            const struct launcher_app *a = &apps[r->app];
            name = a->name;
            detail = a->description[0] ? a->description : a->command;
            draw_icon(g, m.x + 16, y + 7, a->name, tint_of(a->name));
        }
        int tw = m.w - 76;
        gfx_text_fit(g, m.x + 58, y + 20, &ui_font_regular, name, tw, HEX(0x1F2430));
        gfx_text_fit(g, m.x + 58, y + 36, &ui_font_small, detail, tw, HEX(0x7A8292));
        y += LAUNCHER_ROW_H;
    }
    // a scroll bar when the list does not fit
    int all = launcher_rows_height(rows, 0, nrows);
    if (all > list_h) {
        int above = launcher_rows_height(rows, 0, top);
        int bh = list_h * list_h / all, by = ly + above * list_h / all;
        if (bh < 24) bh = 24;
        if (by + bh > ly + list_h) by = ly + list_h - bh;
        gfx_round_fill(g, m.x + m.w - 7, by + 2, 4, bh - 4, 2, RGBA(0, 0, 0, 60));
    }
    gfx_set_clip(g, old);
}

void menu_draw(struct gfx *g) {
    struct gfx_rect m = menu_rect();
    gfx_shadow(g, m.x, m.y, m.w, m.h, 12, 14, 80);
    gfx_round_fill(g, m.x, m.y, m.w, m.h, 12, C_MENU_BG);
    gfx_round_outline(g, m.x, m.y, m.w, m.h, 12, RGBA(0, 0, 0, 30));
    draw_search(g, m);
    draw_rows(g, m);
    // footer: the computer's name, then Restart, Shut down and Log out
    int fy = m.y + m.h - MENU_FOOT;
    gfx_round_fill(g, m.x + 1, fy, m.w - 2, MENU_FOOT - 1, 11, HEX(0xF6F7F9));
    gfx_fill(g, m.x + 1, fy, m.w - 2, 12, HEX(0xF6F7F9));
    gfx_hline(g, m.x + 1, fy, m.w - 2, RGBA(0, 0, 0, 22));
    draw_logo(g, m.x + 16, fy + 13, 22);
    gfx_text_fit(g, m.x + 46, fy + 29, &ui_font_bold, host, foot_rect(NFOOT - 1).x - m.x - 50, HEX(0x1F2430));
    for (int i = 0; i < NFOOT; i++) {
        struct gfx_rect b = foot_rect(i);
        if (S.menu_hover == foot_buttons[i].id) gfx_round_fill(g, b.x, b.y, b.w, b.h, 7, RGBA(0, 0, 0, 18));
        int lw = gfx_text_width(&ui_font_regular, foot_buttons[i].label);
        gfx_text(g, b.x + (b.w - lw) / 2, b.y + 21, &ui_font_regular, foot_buttons[i].label, HEX(0x1F2430));
    }
}
