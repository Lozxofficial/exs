// Small dialog windows: a message, a yes/no question and a text prompt.
#include "ui_internal.h"
#include <stdlib.h>
#include <string.h>

struct dialog {
    ui_window *win;
    ui_widget *entry;
    ui_answer_fn answer;
    ui_input_fn input;
    void *data;
    bool done;
};

static void finish(struct dialog *d, bool yes) {
    if (d->done) return;
    d->done = true;
    if (d->answer) d->answer(yes, d->data);
    if (d->input) d->input(yes ? ui_textbox_text(d->entry) : 0, d->data);
    ui_window_destroy(d->win);
}

static void yes_clicked(ui_widget *w, void *data) { finish(data, true); }
static void no_clicked(ui_widget *w, void *data) { finish(data, false); }

static bool closed(ui_window *win, void *data) {
    struct dialog *d = data;
    if (!d->done) {
        d->done = true;
        if (d->answer) d->answer(false, d->data);
        if (d->input) d->input(0, d->data);
    }
    return true;
}

static struct dialog *dialog_new(ui_window *parent, const char *title, const char *text, int height) {
    struct dialog *d = calloc(1, sizeof(*d));
    int w = 380;
    int tw = gfx_text_width(&ui_font_regular, text) + 48;
    if (tw > w) w = tw > 560 ? 560 : tw;
    d->win = ui_window_new(title, w, height, UI_DIALOG);
    ui_window_on_close(d->win, closed, d);
    (void)parent;
    return d;
}

static ui_widget *body(const char *text) {
    ui_widget *l = ui_label(text);
    ui_label_set_wrap(l, true);
    return l;
}

void ui_message(ui_window *parent, const char *title, const char *text) {
    struct dialog *d = dialog_new(parent, title, text, 130);
    ui_widget *box = ui_vbox(16, 20), *row = ui_hbox(8, 0);
    ui_box_add(box, body(text), true);
    ui_widget *ok = ui_button("OK", yes_clicked, d);
    ui_button_set_primary(ok, true);
    ui_box_add(row, ui_spacer(), true);
    ui_box_add(row, ok, false);
    ui_box_add(box, row, false);
    ui_window_set_content(d->win, box);
    ui_window_show(d->win);
    ui_widget_focus(ok);
}

void ui_confirm(ui_window *parent, const char *title, const char *text, const char *yes_label, ui_answer_fn cb,
                void *data) {
    struct dialog *d = dialog_new(parent, title, text, 130);
    d->answer = cb;
    d->data = data;
    ui_widget *box = ui_vbox(16, 20), *row = ui_hbox(8, 0);
    ui_box_add(box, body(text), true);
    ui_widget *yes = ui_button(yes_label ? yes_label : "OK", yes_clicked, d);
    ui_button_set_primary(yes, true);
    ui_box_add(row, ui_spacer(), true);
    ui_box_add(row, ui_button("Cancel", no_clicked, d), false);
    ui_box_add(row, yes, false);
    ui_box_add(box, row, false);
    ui_window_set_content(d->win, box);
    ui_window_show(d->win);
    ui_widget_focus(yes);
}

static void entry_enter(ui_widget *w, void *data) { finish(data, true); }

void ui_prompt(ui_window *parent, const char *title, const char *label, const char *initial, ui_input_fn cb,
               void *data) {
    struct dialog *d = dialog_new(parent, title, label, 150);
    d->input = cb;
    d->data = data;
    ui_widget *box = ui_vbox(10, 20), *row = ui_hbox(8, 0);
    ui_box_add(box, ui_label(label), false);
    d->entry = ui_textbox(0);
    if (initial) ui_textbox_set_text(d->entry, initial);
    ui_textbox_on_enter(d->entry, entry_enter, d);
    ui_box_add(box, d->entry, false);
    ui_box_add(box, ui_spacer(), true);
    ui_widget *ok = ui_button("OK", yes_clicked, d);
    ui_button_set_primary(ok, true);
    ui_box_add(row, ui_spacer(), true);
    ui_box_add(row, ui_button("Cancel", no_clicked, d), false);
    ui_box_add(row, ok, false);
    ui_box_add(box, row, false);
    ui_window_set_content(d->win, box);
    ui_window_show(d->win);
    ui_widget_focus(d->entry);
}
