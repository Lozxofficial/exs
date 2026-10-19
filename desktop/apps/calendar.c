// Calendar: a month at a time, weeks starting on Monday, with today marked.
// The arrow keys move the selected day, Page Up/Down change the month and
// Home goes back to today; a click picks a day.
#include <exs/input.h>
#include <exsui.h>
#include <stdio.h>
#include <time.h>

static const char *month_names[] = {"January", "February", "March",     "April",   "May",      "June",
                                    "July",    "August",   "September", "October", "November", "December"};
static const char *day_names[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
static const char *long_day_names[] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};

static ui_widget *grid, *title, *detail;
static int year, month, day;          // selected (month 0..11, day 1..31)
static int today_y, today_m, today_d;

static bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static int days_in(int y, int m) {
    static const int n[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 1 && leap(y) ? 29 : n[m];
}

// 0 Monday .. 6 Sunday (Sakamoto's method)
static int weekday(int y, int m, int d) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 2) y--;
    int sun0 = (y + y / 4 - y / 100 + y / 400 + t[m] + d) % 7;
    return (sun0 + 6) % 7;
}

static int day_of_year(int y, int m, int d) {
    int n = d;
    for (int i = 0; i < m; i++) n += days_in(y, i);
    return n;
}

// ISO 8601 week number
static int iso_week(int y, int m, int d) {
    int wd = weekday(y, m, d), doy = day_of_year(y, m, d);
    int w = (doy - wd + 9) / 7; // the week holding this Thursday
    if (w < 1) {
        int py = y - 1;
        int pdoy = doy + (leap(py) ? 366 : 365);
        return (pdoy - wd + 9) / 7;
    }
    int ylen = leap(y) ? 366 : 365;
    if (doy - wd + 3 > ylen) return 1; // its Thursday is in next year
    return w;
}

static void changed(void) {
    char buf[96];
    snprintf(buf, sizeof(buf), "%s %d", month_names[month], year);
    ui_label_set_text(title, buf);
    int doy = day_of_year(year, month, day);
    snprintf(buf, sizeof(buf), "%s %d %s %d  -  day %d, week %d", long_day_names[weekday(year, month, day)], day,
             month_names[month], year, doy, iso_week(year, month, day));
    ui_label_set_text(detail, buf);
    ui_widget_redraw(grid);
    printf("calendar: %s %d\n", month_names[month], year);
    fflush(stdout);
}

static void go_month(int delta) {
    month += delta;
    while (month < 0) month += 12, year--;
    while (month > 11) month -= 12, year++;
    if (day > days_in(year, month)) day = days_in(year, month);
    changed();
}

static void go_day(int delta) {
    day += delta;
    while (day < 1) {
        if (--month < 0) month = 11, year--;
        day += days_in(year, month);
    }
    while (day > days_in(year, month)) {
        day -= days_in(year, month);
        if (++month > 11) month = 0, year++;
    }
    changed();
}

static void go_today(void) {
    year = today_y, month = today_m, day = today_d;
    changed();
}

// --- the month grid ---------------------------------------------------------------------------

#define HEAD 28

static void cell(int width, int height, int *cw, int *ch) {
    *cw = width / 7;
    *ch = (height - HEAD) / 6;
}

static void draw(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    int cw, ch;
    cell(width, height, &cw, &ch);
    for (int i = 0; i < 7; i++) {
        int tw = gfx_text_width(&ui_font_small, day_names[i]);
        gfx_text(g, i * cw + (cw - tw) / 2, 18, &ui_font_small, day_names[i], i >= 5 ? HEX(0xEF4444) : HEX(0x6B7280));
    }
    int first = weekday(year, month, 1), n = days_in(year, month);
    int prev_m = month ? month - 1 : 11, prev_n = days_in(month ? year : year - 1, prev_m);
    for (int k = 0; k < 42; k++) {
        int col = k % 7, row = k / 7, d = k - first + 1;
        int x = col * cw, y = HEAD + row * ch;
        bool inside = d >= 1 && d <= n;
        int shown = inside ? d : d < 1 ? prev_n + d : d - n;
        bool is_today = inside && year == today_y && month == today_m && d == today_d;
        bool is_sel = inside && d == day;
        if (is_sel) gfx_round_fill(g, x + 3, y + 3, cw - 6, ch - 6, 8, UI_COLOR_SELECTION);
        if (is_today) {
            int r = (ch < cw ? ch : cw) / 2 - 6;
            if (r > 16) r = 16;
            gfx_circle_fill(g, x + cw / 2, y + ch / 2, r, UI_COLOR_ACCENT);
        }
        char num[4];
        snprintf(num, sizeof(num), "%d", shown);
        const struct ui_font *f = is_today || is_sel ? &ui_font_bold : &ui_font_regular;
        uint32_t c = !inside ? HEX(0xC0C6D0) : is_today ? HEX(0xFFFFFF) : col >= 5 ? HEX(0xDC2626) : UI_COLOR_TEXT;
        int tw = gfx_text_width(f, num);
        gfx_text(g, x + (cw - tw) / 2, y + ch / 2 + 5, f, num, c);
    }
}

static bool event(ui_widget *w, const ui_event *e, void *data) {
    if (e->type == UI_EVENT_MOUSE_DOWN && e->button == 1) {
        int cw, ch;
        cell(ui_widget_width(w), ui_widget_height(w), &cw, &ch);
        if (e->y < HEAD || cw <= 0 || ch <= 0) return true;
        int col = e->x / cw, row = (e->y - HEAD) / ch;
        if (col > 6 || row > 5) return true;
        int d = row * 7 + col - weekday(year, month, 1) + 1; // below 1 or past the end: the next months
        go_day(d - day);
        ui_widget_focus(w);
        return true;
    }
    if (e->type == UI_EVENT_WHEEL) {
        go_month(e->wheel > 0 ? 1 : -1);
        return true;
    }
    if (e->type != UI_EVENT_KEY) return false;
    switch (e->key) {
    case KEY_LEFT: go_day(-1); return true;
    case KEY_RIGHT: go_day(1); return true;
    case KEY_UP: go_day(-7); return true;
    case KEY_DOWN: go_day(7); return true;
    case KEY_PAGEUP: go_month(-1); return true;
    case KEY_PAGEDOWN: go_month(1); return true;
    case KEY_HOME: go_today(); return true;
    }
    return false;
}

static void prev_clicked(ui_widget *w, void *data) { go_month(-1); }
static void next_clicked(ui_widget *w, void *data) { go_month(1); }
static void today_clicked(ui_widget *w, void *data) { go_today(); }

int main(void) {
    if (ui_init() < 0) return 1;
    time_t t = time(0);
    struct tm tm;
    localtime_r(&t, &tm);
    today_y = year = tm.tm_year + 1900;
    today_m = month = tm.tm_mon;
    today_d = day = tm.tm_mday;

    ui_window *win = ui_window_new("Calendar", 460, 420, UI_RESIZABLE);
    ui_widget *root = ui_vbox(10, 16);
    ui_widget *top = ui_hbox(8, 0);
    title = ui_label("");
    ui_label_set_style(title, UI_TEXT_LARGE);
    ui_box_add(top, title, true);
    ui_box_add(top, ui_button("<", prev_clicked, 0), false);
    ui_box_add(top, ui_button("Today", today_clicked, 0), false);
    ui_box_add(top, ui_button(">", next_clicked, 0), false);
    ui_box_add(root, top, false);
    grid = ui_canvas(draw, event, 0);
    ui_canvas_set_focusable(grid, true);
    ui_widget_set_min_size(grid, 280, 220);
    ui_box_add(root, grid, true);
    detail = ui_label("");
    ui_label_set_color(detail, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(root, detail, false);
    ui_window_set_content(win, root);
    ui_window_show(win);
    ui_window_set_focus(win, grid);
    changed();
    printf("calendar: ready\n");
    fflush(stdout);
    ui_run();
    return 0;
}
