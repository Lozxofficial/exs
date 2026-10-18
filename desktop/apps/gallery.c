// Widget Gallery: every exsui widget in one window.
#include <exsui.h>
#include <stdio.h>
#include <stdlib.h>

static ui_widget *status, *progress, *name, *list;
static double level = 0.35;

static void set_status(const char *s) { ui_label_set_text(status, s); }

static void greet(ui_widget *w, void *data) {
    char buf[160];
    const char *n = ui_textbox_text(name);
    snprintf(buf, sizeof(buf), "Hello, %s!", n[0] ? n : "stranger");
    set_status(buf);
    printf("gallery: %s\n", buf);
    fflush(stdout);
}

static void more(ui_widget *w, void *data) {
    level += 0.15;
    if (level > 1.001) level = 0;
    ui_progress_set(progress, level);
}

static void toggled(ui_widget *w, void *data) {
    set_status(ui_checkbox_checked(w) ? "Dark corners: on" : "Dark corners: off");
}

static void picked(ui_widget *w, void *data) {
    char buf[96];
    snprintf(buf, sizeof(buf), "Selected %s", ui_list_text(w, ui_list_selected(w)));
    set_status(buf);
}

static void about(ui_widget *w, void *data) {
    ui_message(ui_widget_window(w), "About", "exsui widget gallery. Everything here is drawn by the exs UI toolkit.");
}

static void resized(ui_window *win, void *data) {
    printf("gallery: size %dx%d\n", ui_window_width(win), ui_window_height(win));
    fflush(stdout);
}

static void swatch(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    static const uint32_t colors[] = {0x3B82F6, 0x10B981, 0xF59E0B, 0xEF4444, 0x8B5CF6, 0x06B6D4};
    int n = 6, gap = 8, sw = (width - gap * (n - 1)) / n;
    for (int i = 0; i < n; i++) gfx_round_fill(g, i * (sw + gap), 0, sw, height, 8, HEX(colors[i]));
}

int main(void) {
    if (ui_init() < 0) return 1;
    ui_window *win = ui_window_new("Widget Gallery", 560, 440, UI_RESIZABLE);
    ui_widget *root = ui_vbox(12, 18);

    ui_widget *title = ui_label("Widget Gallery");
    ui_label_set_style(title, UI_TEXT_LARGE);
    ui_box_add(root, title, false);

    ui_widget *row = ui_hbox(8, 0);
    name = ui_textbox("Your name");
    ui_textbox_on_enter(name, greet, 0);
    ui_box_add(row, name, true);
    ui_widget *hello = ui_button("Say hello", greet, 0);
    ui_button_set_primary(hello, true);
    ui_box_add(row, hello, false);
    ui_box_add(root, row, false);

    ui_widget *cols = ui_hbox(16, 0);
    list = ui_list();
    const char *fruit[] = {"Apples", "Bananas", "Cherries", "Dates", "Elderberries", "Figs", "Grapes", "Honeydew"};
    for (int i = 0; i < 8; i++) {
        int k = ui_list_add(list, fruit[i], i % 3 == 0 ? "fresh" : 0);
        ui_list_set_icon(list, k, fruit[i][0], HEX(0x3B82F6 + i * 0x101010));
    }
    ui_list_on_select(list, picked, 0);
    ui_box_add(cols, list, true);

    ui_widget *side = ui_vbox(10, 0);
    ui_box_add(side, ui_checkbox("Dark corners", false, toggled, 0), false);
    ui_box_add(side, ui_checkbox("Remember me", true, 0, 0), false);
    progress = ui_progress();
    ui_progress_set(progress, level);
    ui_box_add(side, progress, false);
    ui_box_add(side, ui_button("Fill more", more, 0), false);
    ui_widget *dis = ui_button("Disabled", 0, 0);
    ui_widget_set_enabled(dis, false);
    ui_box_add(side, dis, false);
    ui_widget *sw = ui_canvas(swatch, 0, 0);
    ui_widget_set_min_size(sw, 180, 28);
    ui_box_add(side, sw, false);
    ui_box_add(cols, side, false);
    ui_box_add(root, cols, true);

    ui_box_add(root, ui_separator(), false);
    ui_widget *bottom = ui_hbox(8, 0);
    status = ui_label("Ready");
    ui_label_set_color(status, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(bottom, status, true);
    ui_box_add(bottom, ui_button("About", about, 0), false);
    ui_box_add(root, bottom, false);

    ui_window_set_content(win, root);
    ui_window_on_resize(win, resized, 0);
    ui_window_show(win);
    printf("gallery: window shown\n");
    fflush(stdout);
    ui_run();
    return 0;
}
