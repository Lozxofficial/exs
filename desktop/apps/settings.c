// Settings: the desktop's settings on six pages (Appearance, Windows,
// Keyboard & Mouse, Date & Time, Display, About). Every change is saved at
// once to /usr/etc/desktop/settings (the time zone to /usr/etc/timezone) and
// the desktop told to read it again, so it shows straight away.
//
// Usage: settings [appearance|windows|input|datetime|display|about]
// Ctrl+Tab and Ctrl+Shift+Tab (or Ctrl+Page Down/Up) go to the next or
// previous page, with the keyboard on its first setting.
#include <exs.h>
#include <exs/input.h>
#include <exsui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include "../exsd/settings_file.h"

enum { APPEARANCE, WINDOWS, INPUT, DATETIME, DISPLAY, ABOUT, NPAGES };
static const char *const page_names[NPAGES] = {"Appearance", "Windows", "Keyboard & Mouse",
                                               "Date & Time", "Display",  "About"};
static const char *const page_args[NPAGES] = {"appearance", "windows", "input", "datetime", "display", "about"};
static const char page_icons[NPAGES] = {'A', 'W', 'K', 'T', 'D', 'i'};
static const uint32_t page_tints[NPAGES] = {0x8B5CF6, 0x3B82F6, 0x10B981, 0xF59E0B, 0x06B6D4, 0x6B7280};

static struct desk_settings set;
static ui_window *win;
static ui_widget *sections, *pages[NPAGES], *first_control[NPAGES];
static int page = -1;
static ui_widget *time_label, *date_label, *zone_label, *about_labels[8];
static int nabout;
static ui_widget *wallpaper_picker, *picture_box, *picture_status;

static void save(const char *what, const char *value) {
    if (settings_save(&set) < 0) {
        ui_message(win, "Settings", "The settings could not be saved to " SETTINGS_USER ".");
        return;
    }
    ui_settings_changed();
    printf("settings: %s %s\n", what, value);
    fflush(stdout);
}

// --- time zones ---------------------------------------------------------------------------------

// The offsets in use around the world (minutes east of UTC), without daylight saving.
static const struct zone {
    int minutes;
    const char *places;
} zones[] = {
    {-720, "Baker Island"},         {-660, "Pago Pago"},          {-600, "Honolulu"},
    {-570, "Marquesas Islands"},    {-540, "Anchorage"},          {-480, "Los Angeles, Vancouver"},
    {-420, "Denver, Phoenix"},      {-360, "Chicago, Mexico City"}, {-300, "New York, Toronto, Lima"},
    {-240, "Halifax, Caracas"},     {-210, "St. John's"},         {-180, "Sao Paulo, Buenos Aires"},
    {-120, "South Georgia"},        {-60, "Azores, Cape Verde"},  {0, "London, Lisbon, Accra"},
    {60, "Paris, Berlin, Lagos"},   {120, "Athens, Cairo, Johannesburg"}, {180, "Moscow, Istanbul, Nairobi"},
    {210, "Tehran"},                {240, "Dubai, Baku"},          {270, "Kabul"},
    {300, "Karachi, Tashkent"},     {330, "Mumbai, Delhi, Colombo"}, {345, "Kathmandu"},
    {360, "Dhaka, Almaty"},         {390, "Yangon"},               {420, "Bangkok, Jakarta, Hanoi"},
    {480, "Beijing, Singapore, Perth"}, {525, "Eucla"},            {540, "Tokyo, Seoul"},
    {570, "Adelaide, Darwin"},      {600, "Sydney, Brisbane, Guam"}, {630, "Lord Howe Island"},
    {660, "Noumea, Solomon Islands"}, {720, "Auckland, Fiji"},     {765, "Chatham Islands"},
    {780, "Tonga, Samoa"},          {840, "Kiritimati"},
};
#define NZONES (int)(sizeof(zones) / sizeof(zones[0]))
static int zone; // index into zones

static void zone_name(int z, char *buf, int size) { settings_timezone_name(zones[z].minutes * 60L, buf, size); }

static void zone_from_clock(void) {
    time_t t = time(0);
    struct tm tm;
    localtime_r(&t, &tm);
    zone = 0;
    for (int i = 0; i < NZONES; i++) // the closest
        if (labs(zones[i].minutes * 60L - tm.tm_gmtoff) < labs(zones[zone].minutes * 60L - tm.tm_gmtoff)) zone = i;
}

static void update_time(void) {
    if (!time_label) return;
    time_t t = time(0);
    struct tm tm;
    localtime_r(&t, &tm);
    char buf[64];
    strftime(buf, sizeof(buf), set.clock_24h ? "%H:%M:%S" : "%I:%M:%S %p", &tm);
    ui_label_set_text(time_label, buf);
    strftime(buf, sizeof(buf), "%A %e %B %Y, %Z", &tm);
    ui_label_set_text(date_label, buf);
}

static void zone_changed(void) {
    char name[16], buf[96];
    zone_name(zone, name, sizeof(name));
    snprintf(buf, sizeof(buf), "%s", zones[zone].places);
    ui_label_set_text(zone_label, buf);
    if (settings_save_timezone(zones[zone].minutes * 60L) < 0) {
        ui_message(win, "Settings", "The time zone could not be saved to " TIMEZONE_USER ".");
        return;
    }
    ui_settings_changed(); // the taskbar clock
    printf("settings: timezone %s\n", name);
    fflush(stdout); // the time shown follows within a second: localtime reads the zone once a second

}

// --- the wallpaper picture -------------------------------------------------------------------------

// The chosen picture, decoded once, and its thumbnail as the picker's Picture swatch shows it.
static struct image picture;
static char picture_path[SETTINGS_PATH_MAX];
static uint32_t *thumb;
static int thumb_w, thumb_h, thumb_fit = -1;

static void picture_message(const char *text) {
    ui_label_set_text(picture_status, text);
    printf("settings: %s\n", text);
    fflush(stdout);
}

// Reads set.wallpaper_picture if it isn't the picture already read. False (with why) if it can't.
static bool load_picture(const char **err) {
    if (picture.px && !strcmp(picture_path, set.wallpaper_picture)) return true;
    image_free(&picture);
    free(thumb);
    thumb = 0;
    snprintf(picture_path, sizeof(picture_path), "%s", set.wallpaper_picture);
    if (!picture_path[0]) {
        *err = "no picture chosen";
        return false;
    }
    return image_load(picture_path, &picture, err) == 0;
}

// The Picture swatch: the picture as the screen would show it, shrunk to w x h.
static const uint32_t *picture_thumb(int w, int h) {
    const char *err;
    if (w <= 0 || h <= 0 || !set.wallpaper_picture[0] || !load_picture(&err)) return 0;
    if (thumb && thumb_w == w && thumb_h == h && thumb_fit == set.wallpaper_fit) return thumb;
    free(thumb);
    thumb = malloc((size_t)w * h * 4);
    if (!thumb) return 0;
    thumb_w = w, thumb_h = h, thumb_fit = set.wallpaper_fit;
    uint32_t from, to;
    settings_wallpaper_colors(WALLPAPER_PICTURE, &from, &to);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) thumb[y * w + x] = gfx_mix(from, to, (x * 160 / w + y * 95 / h) & 255);
    // shrunk as the screen is, so FIT, CENTER and TILE look as they will
    int sw = ui_screen_width(), sh = ui_screen_height();
    if (set.wallpaper_fit == IMAGE_CENTER || set.wallpaper_fit == IMAGE_TILE) {
        struct image small = {0, 0, 0};
        small.w = (int)((long)picture.w * w / (sw > 0 ? sw : w)), small.h = (int)((long)picture.h * h / (sh > 0 ? sh : h));
        if (small.w < 1) small.w = 1;
        if (small.h < 1) small.h = 1;
        small.px = malloc((size_t)small.w * small.h * 4);
        if (small.px) {
            memset(small.px, 0, (size_t)small.w * small.h * 4);
            image_draw(&picture, small.px, small.w, small.h, small.w, IMAGE_STRETCH);
            image_draw(&small, thumb, w, h, w, set.wallpaper_fit);
            image_free(&small);
        }
    } else {
        image_draw(&picture, thumb, w, h, w, set.wallpaper_fit);
    }
    return thumb;
}

// --- pickers: canvases that choose one of a few values ---------------------------------------------

enum picker_kind { PICK_WALLPAPER, PICK_ACCENT, PICK_ZONE, PICK_SPEED };

struct picker {
    enum picker_kind kind;
    int *value;
    int min, max;
    bool focused, dragging;
    ui_widget *w;
};

#define SWATCH_GAP 12

static void picker_set(struct picker *p, int v) {
    if (v < p->min) v = p->min;
    if (v > p->max) v = p->max;
    if (v == *p->value) return;
    if (p->kind == PICK_WALLPAPER && v == WALLPAPER_PICTURE && !set.wallpaper_picture[0]) {
        picture_message("Type the file name of a picture below and press Enter.");
        ui_widget_focus(picture_box);
        return;
    }
    *p->value = v;
    ui_widget_redraw(p->w);
    char num[8];
    switch (p->kind) {
    case PICK_WALLPAPER: save("wallpaper", settings_wallpaper_name(v)); break;
    case PICK_ACCENT: save("accent", settings_accent_name(v)); break;
    case PICK_SPEED:
        snprintf(num, sizeof(num), "%d", v);
        save("pointer_speed", num);
        break;
    case PICK_ZONE: zone_changed(); break;
    }
}

static int swatch_width(struct picker *p, int width) {
    int n = p->max - p->min + 1, w = (width - SWATCH_GAP * (n - 1)) / n;
    return w > 120 ? 120 : w;
}

static void draw_picker(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    struct picker *p = data;
    uint32_t accent = settings_accent_color(set.accent);
    if (p->kind == PICK_WALLPAPER || p->kind == PICK_ACCENT) {
        int sw = swatch_width(p, width);
        for (int i = p->min; i <= p->max; i++) {
            int x = (i - p->min) * (sw + SWATCH_GAP);
            bool sel = i == *p->value;
            const char *label;
            if (p->kind == PICK_WALLPAPER) {
                uint32_t a, b;
                settings_wallpaper_colors(i, &a, &b);
                if (sel) gfx_round_fill(g, x, 0, sw, height - 22, 10, accent);
                gfx_round_gradient(g, x + 3, 3, sw - 6, height - 28, 8, a, b);
                const uint32_t *t = i == WALLPAPER_PICTURE ? picture_thumb(sw - 10, height - 32) : 0;
                if (t) gfx_blit(g, x + 5, 5, t, sw - 10, height - 32, sw - 10, false);
                else if (i == WALLPAPER_PICTURE) { // no picture yet: a frame with a "+"
                    int cx = x + sw / 2, cy = (height - 28) / 2;
                    gfx_round_outline(g, cx - 14, cy - 14, 28, 28, 6, RGBA(255, 255, 255, 140));
                    gfx_fill(g, cx - 7, cy - 1, 14, 2, RGBA(255, 255, 255, 200));
                    gfx_fill(g, cx - 1, cy - 7, 2, 14, RGBA(255, 255, 255, 200));
                }
                gfx_fill(g, x + 3, height - 35, sw - 6, 7, RGBA(18, 22, 32, 200)); // a taskbar
                label = settings_wallpaper_label(i);
            } else {
                int r = 16, cx = x + sw / 2, cy = r + 4;
                if (sel) gfx_circle_fill(g, cx, cy, r + 4, gfx_mix(HEX(0xFFFFFF), settings_accent_color(i), 90));
                gfx_circle_fill(g, cx, cy, r, settings_accent_color(i));
                if (sel) gfx_circle_fill(g, cx, cy, 5, HEX(0xFFFFFF));
                label = settings_accent_label(i);
            }
            const struct ui_font *f = sel ? &ui_font_bold : &ui_font_regular;
            int tw = gfx_text_width(f, label);
            gfx_text(g, x + (sw - tw) / 2, height - 6, f, label, sel ? UI_COLOR_TEXT : UI_COLOR_TEXT_SECONDARY);
        }
    } else if (p->kind == PICK_ZONE) {
        int bw = 36;
        gfx_round_fill(g, 0, 0, width, height, 8, UI_COLOR_SURFACE);
        gfx_round_outline(g, 0, 0, width, height, 8, p->focused ? accent : UI_COLOR_BORDER);
        int base = (height + ui_font_bold.ascent - ui_font_bold.descent) / 2;
        gfx_text(g, 14, base, &ui_font_bold, "<", *p->value > p->min ? UI_COLOR_TEXT : UI_COLOR_BORDER);
        gfx_text(g, width - 22, base, &ui_font_bold, ">", *p->value < p->max ? UI_COLOR_TEXT : UI_COLOR_BORDER);
        gfx_vline(g, bw, 6, height - 12, UI_COLOR_BORDER);
        gfx_vline(g, width - bw, 6, height - 12, UI_COLOR_BORDER);
        char name[16];
        zone_name(*p->value, name, sizeof(name));
        int tw = gfx_text_width(&ui_font_bold, name);
        gfx_text(g, (width - tw) / 2, base, &ui_font_bold, name, UI_COLOR_TEXT);
    } else { // PICK_SPEED: a scale with a knob
        int n = p->max - p->min, x0 = 14, x1 = width - 14, y = 14;
        gfx_round_fill(g, x0, y - 2, x1 - x0, 4, 2, UI_COLOR_BORDER);
        int kx = x0 + (x1 - x0) * (*p->value - p->min) / n;
        gfx_round_fill(g, x0, y - 2, kx - x0, 4, 2, accent);
        for (int i = 0; i <= n; i++) gfx_fill(g, x0 + (x1 - x0) * i / n, y + 8, 1, 4, UI_COLOR_TEXT_SECONDARY);
        if (p->focused) gfx_circle_fill(g, kx, y, 13, gfx_mix(HEX(0xFFFFFF), accent, 70));
        gfx_circle_fill(g, kx, y, 9, accent);
        gfx_circle_fill(g, kx, y, 4, HEX(0xFFFFFF));
        gfx_text(g, 0, height - 4, &ui_font_small, "Slow", UI_COLOR_TEXT_SECONDARY);
        int tw = gfx_text_width(&ui_font_small, "Fast");
        gfx_text(g, width - tw, height - 4, &ui_font_small, "Fast", UI_COLOR_TEXT_SECONDARY);
    }
    if (p->focused && (p->kind == PICK_WALLPAPER || p->kind == PICK_ACCENT))
        gfx_round_outline(g, 0, 0, width, height, 10, gfx_mix(HEX(0xFFFFFF), accent, 120));
}

static bool picker_event(ui_widget *w, const ui_event *e, void *data) {
    struct picker *p = data;
    int width = ui_widget_width(w);
    switch (e->type) {
    case UI_EVENT_FOCUS:
    case UI_EVENT_BLUR:
        p->focused = e->type == UI_EVENT_FOCUS;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_DOWN:
        if (e->button != 1) return false;
        ui_widget_focus(w);
        p->dragging = true;
        if (p->kind == PICK_ZONE) {
            if (e->x < width / 3) picker_set(p, *p->value - 1);
            else if (e->x >= width - width / 3) picker_set(p, *p->value + 1);
        } else if (p->kind == PICK_SPEED) {
            int n = p->max - p->min, x0 = 14, x1 = width - 14;
            picker_set(p, p->min + ((e->x - x0) * n + (x1 - x0) / 2) / (x1 - x0 > 0 ? x1 - x0 : 1));
        } else {
            int sw = swatch_width(p, width), i = e->x / (sw + SWATCH_GAP);
            if (e->x - i * (sw + SWATCH_GAP) < sw) picker_set(p, p->min + i);
        }
        return true;
    case UI_EVENT_MOUSE_UP: p->dragging = false; return true;
    case UI_EVENT_MOUSE_MOVE:
        if (p->kind == PICK_SPEED && p->dragging) {
            ui_event down = *e;
            down.type = UI_EVENT_MOUSE_DOWN;
            down.button = 1;
            return picker_event(w, &down, data);
        }
        return false;
    case UI_EVENT_WHEEL: picker_set(p, *p->value + (e->wheel > 0 ? 1 : -1)); return true;
    case UI_EVENT_KEY:
        if (e->mods & (UI_MOD_CTRL | UI_MOD_ALT)) return false;
        switch (e->key) {
        case KEY_LEFT:
        case KEY_UP: picker_set(p, *p->value - 1); return true;
        case KEY_RIGHT:
        case KEY_DOWN: picker_set(p, *p->value + 1); return true;
        case KEY_HOME: picker_set(p, p->min); return true;
        case KEY_END: picker_set(p, p->max); return true;
        }
    }
    return false;
}

static ui_widget *picker(enum picker_kind kind, int *value, int min, int max, int height) {
    static struct picker all[8];
    static int n;
    struct picker *p = &all[n++];
    *p = (struct picker){kind, value, min, max, false, false, 0};
    p->w = ui_canvas(draw_picker, picker_event, p);
    ui_canvas_set_focusable(p->w, true);
    ui_widget_set_min_size(p->w, kind == PICK_ZONE ? 260 : 200, height);
    return p->w;
}

// --- switches and choices -----------------------------------------------------------------------

struct toggle {
    bool *value;
    const char *key;
};

static void toggled(ui_widget *w, void *data) {
    struct toggle *t = data;
    *t->value = ui_checkbox_checked(w);
    save(t->key, *t->value ? "on" : "off");
    if (t->value == &set.clock_24h) update_time();
}

static ui_widget *toggle(const char *text, bool *value, const char *key) {
    static struct toggle all[16];
    static int n;
    struct toggle *t = &all[n++];
    *t = (struct toggle){value, key};
    return ui_checkbox(text, *value, toggled, t);
}

#define CHOICES_MAX 5

struct choice {
    int *value;
    int count;
    const char *key;
    const char *(*name)(int);
    ui_widget *buttons[CHOICES_MAX];
    struct choice_opt {
        struct choice *c;
        int i;
    } opts[CHOICES_MAX];
};

static void chosen(ui_widget *w, void *data) {
    struct choice_opt *o = data;
    struct choice *c = o->c;
    for (int i = 0; i < c->count; i++) ui_button_set_primary(c->buttons[i], i == o->i);
    if (*c->value == o->i) return;
    *c->value = o->i;
    if (c->value == &set.wallpaper_fit) ui_widget_redraw(wallpaper_picker); // its thumbnail
    save(c->key, c->name(o->i));
}

// A row of buttons, the chosen one highlighted.
static ui_widget *choice(int *value, const char *key, const char *(*name)(int), int count, const char *const *labels) {
    static struct choice all[4];
    static int n;
    struct choice *c = &all[n++];
    c->value = value, c->count = count, c->key = key, c->name = name;
    ui_widget *row = ui_hbox(6, 0);
    for (int i = 0; i < count; i++) {
        c->opts[i] = (struct choice_opt){c, i};
        c->buttons[i] = ui_button(labels[i], chosen, &c->opts[i]);
        ui_button_set_primary(c->buttons[i], i == *value);
        ui_box_add(row, c->buttons[i], false);
    }
    ui_box_add(row, ui_spacer(), true);
    return row;
}

// --- the pages ----------------------------------------------------------------------------------

static ui_widget *heading(ui_widget *pg, const char *title, const char *text) {
    ui_widget *t = ui_label(title);
    ui_label_set_style(t, UI_TEXT_BOLD);
    ui_box_add(pg, t, false);
    if (text) {
        ui_widget *d = ui_label(text);
        ui_label_set_color(d, UI_COLOR_TEXT_SECONDARY);
        ui_label_set_wrap(d, true);
        ui_box_add(pg, d, false);
    }
    return t;
}

static ui_widget *new_page(int i, const char *intro) {
    ui_widget *pg = ui_vbox(8, 0);
    ui_widget *t = ui_label(page_names[i]);
    ui_label_set_style(t, UI_TEXT_LARGE);
    ui_box_add(pg, t, false);
    if (intro) {
        ui_widget *d = ui_label(intro);
        ui_label_set_color(d, UI_COLOR_TEXT_SECONDARY);
        ui_label_set_wrap(d, true);
        ui_box_add(pg, d, false);
    }
    ui_box_add(pg, ui_separator(), false);
    pages[i] = pg;
    return pg;
}

// The picture in the box becomes the wallpaper, if it can be read.
static void use_picture(ui_widget *w, void *data) {
    const char *typed = ui_textbox_text(picture_box);
    char path[SETTINGS_PATH_MAX + 1], msg[200];
    while (*typed == ' ') typed++;
    if (!*typed) {
        picture_message("Type the file name of a picture first.");
        return;
    }
    if (typed[0] != '/' && getenv("HOME")) { // relative to the home folder, as Files shows it
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", getenv("HOME"), typed);
        if (!realpath(full, path)) snprintf(path, sizeof(path), "%s", typed);
    } else if (!realpath(typed, path)) {
        snprintf(path, sizeof(path), "%s", typed);
    }
    if (strlen(path) >= SETTINGS_PATH_MAX) {
        picture_message("That file name is too long for the settings (127 characters at most).");
        return;
    }
    struct desk_settings old = set;
    snprintf(set.wallpaper_picture, sizeof(set.wallpaper_picture), "%s", path);
    const char *err;
    if (!load_picture(&err)) {
        snprintf(msg, sizeof(msg), "Can't use %s: %s.", path, err);
        set = old;
        picture_message(msg);
        return;
    }
    ui_textbox_set_text(picture_box, path);
    snprintf(msg, sizeof(msg), "%s, %d x %d pixels.", path, picture.w, picture.h);
    ui_label_set_text(picture_status, msg);
    set.wallpaper = WALLPAPER_PICTURE;
    free(thumb); // the same file may have changed
    thumb = 0;
    ui_widget_redraw(wallpaper_picker);
    save("wallpaper_picture", path);
}

static void appearance_page(void) {
    ui_widget *pg = new_page(APPEARANCE, "How the desktop looks.");
    heading(pg, "Wallpaper", 0);
    first_control[APPEARANCE] = wallpaper_picker = picker(PICK_WALLPAPER, &set.wallpaper, 0, WALLPAPER_COUNT - 1, 104);
    ui_box_add(pg, first_control[APPEARANCE], false);
    ui_widget *row = ui_hbox(8, 0);
    picture_box = ui_textbox("Picture file (BMP, PNG or PPM), e.g. /usr/photo.png");
    ui_textbox_set_text(picture_box, set.wallpaper_picture);
    ui_textbox_on_enter(picture_box, use_picture, 0);
    ui_box_add(row, picture_box, true);
    ui_box_add(row, ui_button("Use picture", use_picture, 0), false);
    ui_box_add(pg, row, false);
    static const char *const fits[] = {"Fill", "Fit", "Stretch", "Center", "Tile"};
    ui_widget *fit_row = choice(&set.wallpaper_fit, "wallpaper_fit", settings_fit_name, IMAGE_FIT_COUNT, fits);
    ui_box_add(pg, fit_row, false);
    picture_status = ui_label("");
    ui_label_set_color(picture_status, UI_COLOR_TEXT_SECONDARY);
    ui_label_set_wrap(picture_status, true);
    ui_box_add(pg, picture_status, false);
    if (set.wallpaper_picture[0]) {
        const char *err;
        char msg[200];
        if (load_picture(&err)) snprintf(msg, sizeof(msg), "%d x %d pixels", picture.w, picture.h);
        else snprintf(msg, sizeof(msg), "Can't read the picture: %s.", err);
        ui_label_set_text(picture_status, msg);
    }
    heading(pg, "Accent colour", "The taskbar, the launcher, the snap preview and the window switcher use it.");
    ui_box_add(pg, picker(PICK_ACCENT, &set.accent, 0, ACCENT_COUNT - 1, 64), false);
    ui_box_add(pg, toggle("Show the exs mark on the wallpaper", &set.wallpaper_mark, "wallpaper_mark"), false);
    ui_box_add(pg, ui_spacer(), true);
}

static void windows_page(void) {
    ui_widget *pg = new_page(WINDOWS, "How the window manager places, tiles and moves windows.");
    first_control[WINDOWS] = toggle("Snap windows dragged to a screen edge (halves, quarters, maximized)",
                                    &set.snap, "snap");
    ui_box_add(pg, first_control[WINDOWS], false);
    heading(pg, "Double click on a title bar", 0);
    static const char *const clicks[] = {"Maximize", "Minimize", "Nothing"};
    ui_box_add(pg, choice(&set.title_click, "title_click", settings_title_click_name, TITLE_CLICK_COUNT, clicks),
               false);
    heading(pg, "New windows open", 0);
    static const char *const places[] = {"Cascaded", "Centered"};
    ui_box_add(pg, choice(&set.placement, "placement", settings_placement_name, PLACE_COUNT, places), false);
    heading(pg, "Shortcuts",
            "Super+arrows tile the window, Super+D shows the desktop, Alt+Tab switches windows, Alt+F4 closes one, "
            "Alt+drag moves a window from anywhere and Ctrl+Alt+T opens a terminal.");
    ui_box_add(pg, ui_spacer(), true);
}

static void input_page(void) {
    ui_widget *pg = new_page(INPUT, 0);
    heading(pg, "Keyboard", 0);
    first_control[INPUT] = toggle("Repeat keys held down", &set.key_repeat, "key_repeat");
    ui_box_add(pg, first_control[INPUT], false);
    ui_box_add(pg, toggle("The Super key on its own opens the launcher", &set.meta_launcher, "meta_launcher"), false);
    ui_box_add(pg, ui_separator(), false);
    heading(pg, "Mouse", "Pointer speed applies to mice; a tablet or touch screen points where you touch.");
    ui_box_add(pg, picker(PICK_SPEED, &set.pointer_speed, POINTER_SPEED_MIN, POINTER_SPEED_MAX, 44), false);
    ui_box_add(pg, toggle("Left-handed (swap the left and right buttons)", &set.left_handed, "left_handed"), false);
    ui_box_add(pg, toggle("Natural scrolling (the content follows the wheel)", &set.natural_scroll,
                          "natural_scroll"),
               false);
    ui_box_add(pg, ui_spacer(), true);
}

static void datetime_page(void) {
    ui_widget *pg = new_page(DATETIME, "The date and time come from the computer's real-time clock, in UTC.");
    time_label = ui_label("");
    ui_label_set_style(time_label, UI_TEXT_LARGE);
    ui_box_add(pg, time_label, false);
    date_label = ui_label("");
    ui_label_set_color(date_label, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(pg, date_label, false);
    heading(pg, "Time zone", 0);
    zone_from_clock();
    ui_widget *row = ui_hbox(12, 0);
    first_control[DATETIME] = picker(PICK_ZONE, &zone, 0, NZONES - 1, 36);
    ui_box_add(row, first_control[DATETIME], false);
    zone_label = ui_label(zones[zone].places);
    ui_label_set_color(zone_label, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(row, zone_label, true);
    ui_box_add(pg, row, false);
    ui_box_add(pg, ui_separator(), false);
    heading(pg, "Taskbar clock", 0);
    ui_box_add(pg, toggle("24-hour clock", &set.clock_24h, "clock_24h"), false);
    ui_box_add(pg, toggle("Show seconds", &set.clock_seconds, "clock_seconds"), false);
    ui_box_add(pg, toggle("Show the date", &set.clock_date, "clock_date"), false);
    ui_box_add(pg, ui_spacer(), true);
    update_time();
}

static ui_widget *info(ui_widget *pg, const char *name, const char *value) {
    ui_widget *row = ui_hbox(12, 0);
    ui_widget *n = ui_label(name);
    ui_label_set_color(n, UI_COLOR_TEXT_SECONDARY);
    ui_widget_set_min_size(n, 150, 0);
    ui_box_add(row, n, false);
    ui_widget *v = ui_label(value);
    ui_box_add(row, v, true);
    ui_box_add(pg, row, false);
    return v;
}

static int gcd(int a, int b) { return b ? gcd(b, a % b) : a; }

static void display_page(void) {
    ui_widget *pg = new_page(DISPLAY, "The screen as the firmware set it up at boot.");
    int w = ui_screen_width(), h = ui_screen_height(), d = gcd(w, h);
    char buf[64];
    snprintf(buf, sizeof(buf), "%d x %d", w, h);
    info(pg, "Resolution", buf);
    snprintf(buf, sizeof(buf), "%d:%d", d ? w / d : 0, d ? h / d : 0);
    if (d && w / d == 8 && h / d == 5) snprintf(buf, sizeof(buf), "16:10");
    info(pg, "Aspect ratio", buf);
    info(pg, "Colours", "32-bit (16.7 million)");
    info(pg, "Scale", "100%");
    snprintf(buf, sizeof(buf), "%d x %d, above a %d-pixel taskbar", w, h - 42, 42);
    info(pg, "Room for windows", buf);
    ui_widget *note = ui_label("exs draws on the UEFI frame buffer (/dev/fb0); the resolution is the one the firmware "
                               "chose. In QEMU it follows the -device options of the display.");
    ui_label_set_color(note, UI_COLOR_TEXT_SECONDARY);
    ui_label_set_wrap(note, true);
    ui_box_add(pg, note, false);
    ui_box_add(pg, ui_spacer(), true);
}

static void draw_logo(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    int s = height < 56 ? height : 56;
    gfx_round_gradient(g, 0, 0, s, s, s / 4, HEX(0x60A5FA), HEX(0x7C3AED));
    int tw = gfx_text_width(&ui_font_large, "e");
    gfx_text(g, (s - tw) / 2, (s + ui_font_large.ascent - ui_font_large.descent) / 2, &ui_font_large, "e",
             HEX(0xFFFFFF));
}

static void update_about(void) {
    if (!nabout) return;
    struct utsname u;
    struct sysinfo si;
    char buf[160], host[64];
    int i = 0;
    if (uname(&u) == 0) {
        snprintf(buf, sizeof(buf), "%s %s", u.sysname, u.release);
        ui_label_set_text(about_labels[i++], buf);
        snprintf(buf, sizeof(buf), "%s, %s", u.version, u.machine);
        ui_label_set_text(about_labels[i++], buf);
    } else {
        i += 2;
    }
    if (gethostname(host, sizeof(host)) < 0 || !host[0]) strcpy(host, "exs");
    ui_label_set_text(about_labels[i++], host);
    if (sysinfo(&si) == 0) {
        unsigned long unit = si.mem_unit ? si.mem_unit : 1;
        unsigned long total = si.totalram * unit >> 20, used = (si.totalram - si.freeram) * unit >> 20;
        snprintf(buf, sizeof(buf), "%lu MiB in use of %lu MiB", used, total);
        ui_label_set_text(about_labels[i++], buf);
        long up = si.uptime;
        if (up >= 3600) snprintf(buf, sizeof(buf), "%ld h %ld min", up / 3600, up / 60 % 60);
        else snprintf(buf, sizeof(buf), "%ld min %ld s", up / 60, up % 60);
        ui_label_set_text(about_labels[i++], buf);
    }
    static struct exs_procinfo procs[256];
    snprintf(buf, sizeof(buf), "%d", exs_proclist(procs, 256));
    ui_label_set_text(about_labels[5], buf);
}

static void about_page(void) {
    ui_widget *pg = new_page(ABOUT, 0);
    ui_widget *top = ui_hbox(14, 0);
    ui_widget *logo = ui_canvas(draw_logo, 0, 0);
    ui_widget_set_min_size(logo, 56, 56);
    ui_box_add(top, logo, false);
    ui_widget *names = ui_vbox(2, 0);
    ui_widget *t = ui_label("exs");
    ui_label_set_style(t, UI_TEXT_LARGE);
    ui_box_add(names, t, false);
    ui_widget *d = ui_label("A from-scratch x86_64 operating system: its own UEFI loader, kernel, C library, "
                            "package manager and desktop.");
    ui_label_set_color(d, UI_COLOR_TEXT_SECONDARY);
    ui_label_set_wrap(d, true);
    ui_box_add(names, d, false);
    ui_box_add(top, names, true);
    ui_box_add(pg, top, false);
    ui_box_add(pg, ui_separator(), false);
    static const char *const rows[] = {"Version", "Build", "Host name", "Memory", "Up for", "Processes"};
    for (int i = 0; i < 6; i++) about_labels[nabout++] = info(pg, rows[i], "");
    char buf[32];
    snprintf(buf, sizeof(buf), "%d x %d", ui_screen_width(), ui_screen_height());
    info(pg, "Screen", buf);
    ui_box_add(pg, ui_spacer(), true);
    update_about();
}

// --- the window ---------------------------------------------------------------------------------

static void show_page(int i, bool focus) {
    if (i < 0 || i >= NPAGES) return;
    page = i;
    for (int k = 0; k < NPAGES; k++) ui_widget_set_visible(pages[k], k == i);
    ui_list_set_selected(sections, i);
    if (focus && first_control[i]) ui_window_set_focus(win, first_control[i]);
    if (i == DATETIME) update_time();
    if (i == ABOUT) update_about();
    printf("settings: page %s\n", page_args[i]);
    fflush(stdout);
}

static void section_selected(ui_widget *w, void *data) {
    int i = ui_list_selected(w);
    if (i >= 0 && i != page) show_page(i, false);
}

static bool keys(ui_window *w, const ui_event *e, void *data) {
    if (!(e->mods & UI_MOD_CTRL)) return false;
    bool back = e->key == KEY_PAGEUP || (e->key == KEY_TAB && (e->mods & UI_MOD_SHIFT));
    if (e->key == KEY_TAB || e->key == KEY_PAGEDOWN || e->key == KEY_PAGEUP) {
        show_page((page + (back ? NPAGES - 1 : 1)) % NPAGES, true);
        return true;
    }
    return false;
}

static void tick(void *data) {
    if (page == DATETIME) update_time();
    if (page == ABOUT) update_about();
}

int main(int argc, char **argv) {
    if (ui_init() < 0) return 1;
    settings_load(&set);
    int start = APPEARANCE;
    for (int i = 0; argc > 1 && i < NPAGES; i++)
        if (!strcmp(argv[1], page_args[i])) start = i;

    win = ui_window_new("Settings", 780, 600, UI_RESIZABLE);
    ui_widget *root = ui_hbox(0, 0);
    sections = ui_list();
    for (int i = 0; i < NPAGES; i++) {
        ui_list_add(sections, page_names[i], 0);
        ui_list_set_icon(sections, i, page_icons[i], HEX(page_tints[i]));
    }
    ui_widget_set_min_size(sections, 200, 0);
    ui_list_on_select(sections, section_selected, 0);
    ui_box_add(root, sections, false);
    ui_widget *content = ui_vbox(0, 20);
    ui_box_set_background(content, UI_COLOR_BG);
    appearance_page();
    windows_page();
    input_page();
    datetime_page();
    display_page();
    about_page();
    for (int i = 0; i < NPAGES; i++) ui_box_add(content, pages[i], true);
    ui_box_add(root, content, true);
    ui_window_set_content(win, root);
    ui_window_on_key(win, keys, 0);
    ui_window_show(win);
    show_page(start, true);
    ui_timer_add(250, true, tick, 0);
    printf("settings: ready\n");
    fflush(stdout);
    ui_run();
    return 0;
}
