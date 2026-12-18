// Welcome: what opens over the desktop the first time exs starts. Quick ways
// to update the system, find software, make the desktop your own and open the
// usual apps, the keys worth knowing, and a switch for whether it opens again
// at the next start (the "welcome" desktop setting, which exsd reads).
//
// Usage: welcome
// Escape or Close closes it. Tab moves between the tiles; Enter or Space
// opens the one with the keyboard.
#include <exs/input.h>
#include <exsui.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include "../exsd/settings_file.h"

struct tile {
    char icon;
    uint32_t tint;
    const char *title, *detail;
    const char *command; // what ui_launch starts
    const char *log;     // the word it logs as "welcome: open <log>"
    bool hover, down, focused;
};

// Updating keeps the terminal open afterwards (a shell), so what pkg said can be read.
static struct tile tiles[] = {
    {'U', 0x10B981, "Update exs", "Upgrade every package",
     "terminal sh -c 'pkg update; pkg -y upgrade; echo; echo Up to date. Type exit to close.; sh'", "update", false, false, false},
    {'S', 0x3B82F6, "Find software", "Browse and install apps", "software", "software", false, false, false},
    {'A', 0x8B5CF6, "Make it yours", "Wallpaper and colours", "settings appearance", "appearance", false, false, false},
    {'F', 0xF59E0B, "Files", "Disks and folders", "files", "files", false, false, false},
    {'T', 0x1F2430, "Terminal", "The command line", "terminal", "terminal", false, false, false},
    {'i', 0x06B6D4, "About this PC", "Version and memory", "settings about", "about", false, false, false},
};
#define NTILES (int)(sizeof(tiles) / sizeof(tiles[0]))

static const char *const keys[][2] = {
    {"Super", "open the launcher"},          {"Alt+Tab", "switch between windows"},
    {"Super+Arrows", "tile or maximize"},    {"Super+D", "show the desktop"},
    {"Ctrl+Alt+T", "open a terminal"},       {"Alt+F4", "close a window"},
};
#define NKEYS (int)(sizeof(keys) / sizeof(keys[0]))

static ui_window *win;
static char release[80] = "exs";

static void log_line(const char *what, const char *value) {
    printf("welcome: %s %s\n", what, value);
    fflush(stdout);
}

// --- the banner -------------------------------------------------------------------------------

static void draw_banner(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    gfx_gradient(g, 0, 0, width, height, HEX(0x1E3A8A), HEX(0x4C1D95));
    // soft rings in the right corner, for some depth
    for (int r = 150; r >= 60; r -= 30) gfx_circle_fill(g, width - 40, height + 10, r, RGBA(255, 255, 255, 10));
    int s = 56, x = 24, y = (height - s) / 2;
    gfx_round_gradient(g, x, y, s, s, s / 4, HEX(0x60A5FA), HEX(0x7C3AED));
    gfx_round_outline(g, x, y, s, s, s / 4, RGBA(255, 255, 255, 60));
    int tw = gfx_text_width(&ui_font_large, "e");
    gfx_text(g, x + (s - tw) / 2, y + (s + ui_font_large.ascent - ui_font_large.descent) / 2, &ui_font_large, "e",
             HEX(0xFFFFFF));
    int tx = x + s + 18;
    gfx_text(g, tx, y + 4 + ui_font_large.ascent, &ui_font_large, "Welcome to exs", HEX(0xFFFFFF));
    gfx_text_fit(g, tx, y + s - 6, &ui_font_regular, release, width - tx - 16, RGBA(255, 255, 255, 190));
}

// --- tiles ------------------------------------------------------------------------------------

static void open_tile(struct tile *t) {
    log_line("open", t->log);
    ui_launch(t->command);
}

static void draw_tile(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    struct tile *t = data;
    uint32_t bg = t->down ? HEX(0xE8ECF2) : t->hover ? HEX(0xF1F4F8) : UI_COLOR_SURFACE;
    width--, height--; // the canvas's last column and row are not drawn
    gfx_round_fill(g, 0, 0, width, height, 10, bg);
    uint32_t edge = t->focused ? UI_COLOR_ACCENT : t->hover ? HEX(0xB8C2D0) : UI_COLOR_BORDER;
    gfx_round_outline(g, 0, 0, width, height, 10, edge);
    if (t->focused) gfx_round_outline(g, 1, 1, width - 2, height - 2, 9, WITH_ALPHA(UI_COLOR_ACCENT, 110));
    int s = 36, ix = 12, iy = (height - s) / 2;
    gfx_round_fill(g, ix, iy, s, s, 9, HEX(t->tint));
    char icon[2] = {t->icon, 0};
    int iw = gfx_text_width(&ui_font_bold, icon);
    gfx_text(g, ix + (s - iw) / 2, iy + (s + ui_font_bold.ascent - ui_font_bold.descent) / 2, &ui_font_bold, icon,
             HEX(0xFFFFFF));
    int tx = ix + s + 12, mid = height / 2;
    gfx_text_fit(g, tx, mid - 3, &ui_font_bold, t->title, width - tx - 8, UI_COLOR_TEXT);
    gfx_text_fit(g, tx, mid + ui_font_small.ascent + 3, &ui_font_small, t->detail, width - tx - 8,
                 UI_COLOR_TEXT_SECONDARY);
}

static bool tile_event(ui_widget *w, const ui_event *e, void *data) {
    struct tile *t = data;
    switch (e->type) {
    case UI_EVENT_ENTER: t->hover = true; break;
    case UI_EVENT_LEAVE: t->hover = t->down = false; break;
    case UI_EVENT_MOUSE_DOWN:
        if (e->button != 1) return false;
        t->down = true;
        ui_widget_focus(w);
        break;
    case UI_EVENT_MOUSE_UP:
        if (e->button != 1) return false;
        if (t->down && t->hover) open_tile(t);
        t->down = false;
        break;
    case UI_EVENT_KEY:
        if (e->key != KEY_ENTER && e->key != KEY_KPENTER && e->key != KEY_SPACE) return false;
        open_tile(t);
        return true;
    case UI_EVENT_FOCUS:
    case UI_EVENT_BLUR: t->focused = e->type == UI_EVENT_FOCUS; break;
    default: return false;
    }
    ui_widget_redraw(w);
    return true;
}

// --- the bottom row ---------------------------------------------------------------------------

static void startup_toggled(ui_widget *w, void *data) {
    struct desk_settings set;
    settings_load(&set);
    set.welcome = ui_checkbox_checked(w);
    if (settings_save(&set) < 0) {
        ui_message(win, "Welcome", "The setting could not be saved to " SETTINGS_USER ".");
        return;
    }
    ui_settings_changed();
    log_line("show at startup", set.welcome ? "on" : "off");
}

static void close_clicked(ui_widget *w, void *data) { ui_quit(); }

static bool key(ui_window *w, const ui_event *e, void *data) {
    if (e->key != KEY_ESC) return false;
    ui_quit();
    return true;
}

static ui_widget *section(const char *text) {
    ui_widget *l = ui_label(text);
    ui_label_set_style(l, UI_TEXT_BOLD);
    return l;
}

int main(void) {
    if (ui_init() < 0) return 1;
    struct utsname u;
    if (uname(&u) == 0)
        snprintf(release, sizeof(release), "%s %s on %s. Here are a few places to start.", u.sysname, u.release,
                 u.machine);
    struct desk_settings set;
    settings_load(&set);

    win = ui_window_new("Welcome", 720, 530, 0);
    ui_window_on_key(win, key, 0);
    ui_widget *outer = ui_vbox(0, 0);
    ui_widget *banner = ui_canvas(draw_banner, 0, 0);
    ui_widget_set_min_size(banner, 0, 104);
    ui_box_add(outer, banner, false);

    ui_widget *body = ui_vbox(10, 18);
    ui_box_add(body, section("Get started"), false);
    for (int row = 0; row < NTILES / 3; row++) {
        ui_widget *line = ui_hbox(10, 0);
        for (int i = row * 3; i < row * 3 + 3; i++) {
            ui_widget *t = ui_canvas(draw_tile, tile_event, &tiles[i]);
            ui_canvas_set_focusable(t, true);
            ui_widget_set_min_size(t, 0, 62);
            ui_box_add(line, t, true);
        }
        ui_box_add(body, line, false);
    }

    ui_box_add(body, section("Keys worth knowing"), false);
    for (int row = 0; row < NKEYS / 2; row++) {
        ui_widget *line = ui_hbox(10, 0);
        for (int i = row * 2; i < row * 2 + 2; i++) { // two columns of the same width
            ui_widget *half = ui_hbox(10, 0);
            ui_widget *k = ui_label(keys[i][0]);
            ui_label_set_style(k, UI_TEXT_BOLD);
            ui_widget_set_min_size(k, 116, 0);
            ui_box_add(half, k, false);
            ui_widget *d = ui_label(keys[i][1]);
            ui_label_set_color(d, UI_COLOR_TEXT_SECONDARY);
            ui_widget_set_min_size(d, 190, 0); // wider than any, so both halves start out alike
            ui_box_add(half, d, true);
            ui_box_add(line, half, true);
        }
        ui_box_add(body, line, false);
    }
    ui_widget *more = ui_label("The exs button at the bottom left opens the launcher too: type to search, "
                               "or type a command and press Enter to run it.");
    ui_label_set_color(more, UI_COLOR_TEXT_SECONDARY);
    ui_label_set_wrap(more, true);
    ui_box_add(body, more, false);
    ui_box_add(body, ui_spacer(), true);

    ui_box_add(body, ui_separator(), false);
    ui_widget *bottom = ui_hbox(8, 0);
    ui_box_add(bottom, ui_checkbox("Open Welcome when exs starts", set.welcome, startup_toggled, 0), true);
    ui_widget *close = ui_button("Close", close_clicked, 0);
    ui_button_set_primary(close, true);
    ui_box_add(bottom, close, false);
    ui_box_add(body, bottom, false);
    ui_box_add(outer, body, true);

    ui_window_set_content(win, outer);
    ui_window_show(win);
    ui_window_set_focus(win, close); // so a stray Enter only closes it
    printf("welcome: ready\n");
    fflush(stdout);
    ui_run();
    return 0;
}
