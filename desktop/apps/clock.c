// Clock: the time on a clock face and in figures with the date, a stopwatch
// with laps, and a countdown timer. Space starts and stops the stopwatch or
// the timer on show.
#include <exs/input.h>
#include <exsui.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum page { CLOCK, STOPWATCH, TIMER };
static enum page page;
static ui_window *win;
static ui_widget *pages[3], *tabs[3];
static ui_widget *face, *time_label, *date_label;
static ui_widget *sw_label, *sw_start, *sw_lap, *laps;
static ui_widget *tm_label, *tm_start, *tm_plus[3];

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void format_ms(char *buf, int size, uint64_t ms, bool tenths) {
    unsigned h = ms / 3600000, m = ms / 60000 % 60, s = ms / 1000 % 60;
    if (tenths && h) snprintf(buf, size, "%u:%02u:%02u.%u", h, m, s, (unsigned)(ms / 100 % 10));
    else if (tenths) snprintf(buf, size, "%02u:%02u.%u", m, s, (unsigned)(ms / 100 % 10));
    else if (h) snprintf(buf, size, "%u:%02u:%02u", h, m, s);
    else snprintf(buf, size, "%02u:%02u", m, s);
}

static int rnd(double x) { return (int)floor(x + 0.5); }

// --- the clock --------------------------------------------------------------------------

// A hand from the centre, turn (0..1) round from 12, with a short tail.
static void hand(struct gfx *g, int cx, int cy, double turn, int len, int width, uint32_t color) {
    double a = turn * 2 * M_PI;
    double dx = sin(a), dy = -cos(a);
    if (width <= 1) {
        gfx_line(g, cx - rnd(dx * 14), cy - rnd(dy * 14), cx + rnd(dx * len), cy + rnd(dy * len), color);
        return;
    }
    for (int i = -8; i <= len; i++) gfx_circle_fill(g, cx + rnd(dx * i), cy + rnd(dy * i), width / 2, color);
}

static void draw_face(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    int r = (width < height ? width : height) / 2 - 8;
    if (r < 20) return;
    int cx = width / 2, cy = height / 2;
    gfx_circle_fill(g, cx, cy + 3, r + 2, RGBA(0, 0, 0, 30));
    gfx_circle_fill(g, cx, cy, r, HEX(0xD5DAE1));
    gfx_circle_fill(g, cx, cy, r - 2, HEX(0xFFFFFF));
    for (int i = 0; i < 60; i++) {
        double a = i * M_PI / 30, dx = sin(a), dy = -cos(a);
        int inner = r - (i % 5 ? 8 : 16);
        uint32_t c = i % 5 ? HEX(0xB8BFCB) : HEX(0x3A4150);
        gfx_line(g, cx + rnd(dx * inner), cy + rnd(dy * inner), cx + rnd(dx * (r - 5)),
                 cy + rnd(dy * (r - 5)), c);
        if (!(i % 5)) gfx_line(g, cx + rnd(dx * inner) + 1, cy + rnd(dy * inner),
                               cx + rnd(dx * (r - 5)) + 1, cy + rnd(dy * (r - 5)), c);
    }
    for (int n = 1; n <= 12; n++) {
        char num[3];
        snprintf(num, sizeof(num), "%d", n);
        double a = n * M_PI / 6;
        int tx = cx + rnd(sin(a) * (r - 32)), ty = cy - rnd(cos(a) * (r - 32));
        int tw = gfx_text_width(&ui_font_bold, num);
        gfx_text(g, tx - tw / 2, ty + 5, &ui_font_bold, num, HEX(0x1F2430));
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t t = ts.tv_sec;
    struct tm tm;
    localtime_r(&t, &tm);
    double sec = tm.tm_sec + ts.tv_nsec / 1e9;
    double min = tm.tm_min + sec / 60, hour = tm.tm_hour % 12 + min / 60;
    hand(g, cx, cy, hour / 12, r * 5 / 10, 5, HEX(0x1F2430));
    hand(g, cx, cy, min / 60, r * 75 / 100, 3, HEX(0x1F2430));
    hand(g, cx, cy, (double)tm.tm_sec / 60, r * 85 / 100, 1, HEX(0xEF4444));
    gfx_circle_fill(g, cx, cy, 5, HEX(0xEF4444));
    gfx_circle_fill(g, cx, cy, 2, HEX(0xFFFFFF));
}

static void update_clock(void) {
    static time_t last;
    time_t t = time(0);
    if (t == last) return; // the hands move once a second
    last = t;
    struct tm tm;
    localtime_r(&t, &tm);
    char buf[64];
    strftime(buf, sizeof(buf), "%H:%M:%S", &tm);
    ui_label_set_text(time_label, buf);
    strftime(buf, sizeof(buf), "%A %d %B %Y", &tm);
    ui_label_set_text(date_label, buf);
    ui_widget_redraw(face);
}

// --- the stopwatch ------------------------------------------------------------------------

static bool sw_running;
static uint64_t sw_start_ms, sw_banked, sw_last_lap;
static int nlaps;

static uint64_t sw_elapsed(void) { return sw_banked + (sw_running ? now_ms() - sw_start_ms : 0); }

static void sw_show(void) {
    char buf[32];
    format_ms(buf, sizeof(buf), sw_elapsed(), true);
    ui_label_set_text(sw_label, buf);
}

static void sw_toggle(ui_widget *w, void *data) {
    if (sw_running) sw_banked += now_ms() - sw_start_ms;
    else sw_start_ms = now_ms();
    sw_running = !sw_running;
    ui_button_set_text(sw_start, sw_running ? "Stop" : "Start");
    ui_button_set_text(sw_lap, sw_running ? "Lap" : "Reset");
    sw_show();
    printf("clock: stopwatch %s\n", sw_running ? "started" : "stopped");
    fflush(stdout);
}

static void sw_lap_or_reset(ui_widget *w, void *data) {
    if (sw_running) {
        uint64_t e = sw_elapsed();
        char total[32], split[32], text[64];
        format_ms(total, sizeof(total), e, true);
        format_ms(split, sizeof(split), e - sw_last_lap, true);
        sw_last_lap = e;
        snprintf(text, sizeof(text), "Lap %d   +%s", ++nlaps, split);
        int k = ui_list_add(laps, text, total);
        ui_list_set_selected(laps, k);
        return;
    }
    sw_banked = sw_last_lap = 0;
    nlaps = 0;
    ui_list_clear(laps);
    sw_show();
}

// --- the timer ------------------------------------------------------------------------------

static bool tm_running;
static uint64_t tm_end_ms, tm_left = 5 * 60000; // what is left while stopped

static uint64_t tm_remaining(void) {
    if (!tm_running) return tm_left;
    uint64_t t = now_ms();
    return t >= tm_end_ms ? 0 : tm_end_ms - t;
}

static void tm_show(void) {
    char buf[32];
    uint64_t left = tm_remaining();
    format_ms(buf, sizeof(buf), left + (tm_running && left ? 999 : 0), false); // counts down whole seconds
    ui_label_set_text(tm_label, buf);
    for (int i = 0; i < 3; i++) ui_widget_set_enabled(tm_plus[i], !tm_running);
}

static void tm_toggle(ui_widget *w, void *data) {
    if (tm_running) {
        tm_left = tm_remaining();
        tm_running = false;
    } else if (tm_left) {
        tm_end_ms = now_ms() + tm_left;
        tm_running = true;
    }
    ui_button_set_text(tm_start, tm_running ? "Pause" : "Start");
    tm_show();
}

static void tm_add(ui_widget *w, void *data) {
    tm_left += (uint64_t)(long)data * 1000;
    if (tm_left > 99 * 3600000ull) tm_left = 99 * 3600000ull;
    tm_show();
}

static void tm_reset(ui_widget *w, void *data) {
    tm_running = false;
    tm_left = 0;
    ui_button_set_text(tm_start, "Start");
    tm_show();
}

static void tm_finished(void) {
    tm_running = false;
    tm_left = 0;
    ui_button_set_text(tm_start, "Start");
    tm_show();
    printf("clock: timer finished\n");
    fflush(stdout);
    ui_message(win, "Timer", "Time is up.");
}

// --- the window -----------------------------------------------------------------------------

static void tick(void *data) {
    if (page == CLOCK) update_clock();
    if (sw_running && page == STOPWATCH) sw_show();
    if (tm_running) {
        if (!tm_remaining()) tm_finished();
        else if (page == TIMER) tm_show();
    }
}

static void show_page(ui_widget *w, void *data) {
    page = (enum page)(long)data;
    for (int i = 0; i < 3; i++) {
        ui_widget_set_visible(pages[i], i == (int)page);
        ui_button_set_primary(tabs[i], i == (int)page);
    }
    tick(0);
    sw_show();
    tm_show();
}

static bool keys(ui_window *w, const ui_event *e, void *data) {
    if (e->key == KEY_SPACE && !e->mods) {
        if (page == STOPWATCH) sw_toggle(0, 0);
        else if (page == TIMER) tm_toggle(0, 0);
        return page != CLOCK;
    }
    if (e->key == KEY_TAB && (e->mods & UI_MOD_CTRL)) {
        show_page(0, (void *)(long)((page + 1) % 3));
        return true;
    }
    return false;
}

static ui_widget *big_label(const char *text) {
    ui_widget *l = ui_label(text);
    ui_label_set_style(l, UI_TEXT_LARGE);
    ui_label_set_align(l, UI_ALIGN_CENTER);
    return l;
}

int main(void) {
    if (ui_init() < 0) return 1;
    win = ui_window_new("Clock", 380, 470, UI_RESIZABLE);
    ui_widget *root = ui_vbox(12, 16);

    ui_widget *tabrow = ui_hbox(6, 0);
    static const char *names[] = {"Clock", "Stopwatch", "Timer"};
    for (long i = 0; i < 3; i++) {
        tabs[i] = ui_button(names[i], show_page, (void *)i);
        ui_box_add(tabrow, tabs[i], true);
    }
    ui_box_add(root, tabrow, false);

    pages[CLOCK] = ui_vbox(6, 0);
    face = ui_canvas(draw_face, 0, 0);
    ui_widget_set_min_size(face, 220, 220);
    ui_box_add(pages[CLOCK], face, true);
    time_label = big_label("");
    ui_box_add(pages[CLOCK], time_label, false);
    date_label = ui_label("");
    ui_label_set_align(date_label, UI_ALIGN_CENTER);
    ui_label_set_color(date_label, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(pages[CLOCK], date_label, false);

    pages[STOPWATCH] = ui_vbox(10, 0);
    sw_label = big_label("00:00.0");
    ui_box_add(pages[STOPWATCH], sw_label, false);
    ui_widget *row = ui_hbox(8, 0);
    sw_start = ui_button("Start", sw_toggle, 0);
    ui_button_set_primary(sw_start, true);
    ui_box_add(row, sw_start, true);
    sw_lap = ui_button("Reset", sw_lap_or_reset, 0);
    ui_box_add(row, sw_lap, true);
    ui_box_add(pages[STOPWATCH], row, false);
    laps = ui_list();
    ui_box_add(pages[STOPWATCH], laps, true);

    pages[TIMER] = ui_vbox(10, 0);
    tm_label = big_label("");
    ui_box_add(pages[TIMER], tm_label, false);
    ui_widget *plus = ui_hbox(8, 0);
    static const char *amounts[] = {"+10 s", "+1 min", "+5 min"};
    static const long secs[] = {10, 60, 300};
    for (int i = 0; i < 3; i++) {
        tm_plus[i] = ui_button(amounts[i], tm_add, (void *)secs[i]);
        ui_box_add(plus, tm_plus[i], true);
    }
    ui_box_add(pages[TIMER], plus, false);
    row = ui_hbox(8, 0);
    tm_start = ui_button("Start", tm_toggle, 0);
    ui_button_set_primary(tm_start, true);
    ui_box_add(row, tm_start, true);
    ui_box_add(row, ui_button("Reset", tm_reset, 0), true);
    ui_box_add(pages[TIMER], row, false);
    ui_box_add(pages[TIMER], ui_spacer(), true);

    for (int i = 0; i < 3; i++) ui_box_add(root, pages[i], true);
    ui_window_set_content(win, root);
    ui_window_on_key(win, keys, 0);
    show_page(0, (void *)CLOCK);
    ui_timer_add(100, true, tick, 0);
    ui_window_show(win);
    printf("clock: ready\n");
    fflush(stdout);
    ui_run();
    return 0;
}
