// Text Editor: edit one text file at a time.
// Ctrl+S saves, Ctrl+O opens, Ctrl+N starts a new file.
#include <errno.h>
#include <exs/input.h>
#include <exsui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ui_window *win;
static ui_widget *area, *status, *position;
static char path[512]; // empty: a new, unsaved file
static void (*after_save)(void);

static const char *base_name(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static void update_title(void) {
    char t[600];
    snprintf(t, sizeof(t), "%s%s - Text Editor", ui_textarea_modified(area) ? "• " : "",
             path[0] ? base_name(path) : "Untitled");
    ui_window_set_title(win, t);
}

static void update_position(void) {
    int line, col;
    ui_textarea_cursor(area, &line, &col);
    char buf[64];
    snprintf(buf, sizeof(buf), "Line %d, column %d", line, col);
    ui_label_set_text(position, buf);
}

static void changed(ui_widget *w, void *data) {
    update_title();
    update_position();
}

static void set_status(const char *s) { ui_label_set_text(status, s); }

static bool load(const char *p) {
    FILE *f = fopen(p, "r");
    char msg[600];
    if (!f) {
        if (errno == ENOENT) { // a new file with that name
            snprintf(path, sizeof(path), "%s", p);
            ui_textarea_set_text(area, "");
            ui_textarea_set_modified(area, false);
            snprintf(msg, sizeof(msg), "New file %s", p);
            set_status(msg);
            update_title();
            return true;
        }
        snprintf(msg, sizeof(msg), "Can't open %s: %s", p, strerror(errno));
        ui_message(win, "Text Editor", msg);
        return false;
    }
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    size_t n;
    while ((n = fread(buf + len, 1, cap - len - 1, f)) > 0) {
        len += n;
        if (cap - len < 1024) buf = realloc(buf, cap *= 2);
    }
    fclose(f);
    buf[len] = 0;
    snprintf(path, sizeof(path), "%s", p);
    ui_textarea_set_text(area, buf);
    ui_textarea_set_modified(area, false);
    free(buf);
    snprintf(msg, sizeof(msg), "Opened %s (%zu bytes)", p, len);
    set_status(msg);
    update_title();
    update_position();
    return true;
}

static bool write_file(void) {
    FILE *f = fopen(path, "w");
    char msg[600];
    const char *text = ui_textarea_text(area);
    size_t len = strlen(text);
    if (!f || fwrite(text, 1, len, f) != len || fclose(f) != 0) {
        snprintf(msg, sizeof(msg), "Can't save %s: %s", path, strerror(errno));
        ui_message(win, "Text Editor", msg);
        return false;
    }
    ui_textarea_set_modified(area, false);
    snprintf(msg, sizeof(msg), "Saved %s (%zu bytes)", path, len);
    set_status(msg);
    update_title();
    if (after_save) {
        void (*next)(void) = after_save;
        after_save = 0;
        next();
    }
    return true;
}

static void save_as_answer(const char *p, void *data) {
    if (!p || !*p) {
        after_save = 0;
        return;
    }
    snprintf(path, sizeof(path), "%s", p);
    write_file();
}

static void save_as(ui_widget *w, void *data) {
    ui_prompt(win, "Save as", "File name", path[0] ? path : "/home/untitled.txt", save_as_answer, 0);
}

static void save(ui_widget *w, void *data) {
    if (path[0]) write_file();
    else save_as(0, 0);
}

// Runs `then` once unsaved changes are saved or discarded.
static void (*pending)(void);
static void discard_answer(bool yes, void *data) {
    if (yes) {
        ui_textarea_set_modified(area, false);
        void (*next)(void) = pending;
        pending = 0;
        if (next) next();
    }
}

static void check_unsaved(void (*then)(void)) {
    if (!ui_textarea_modified(area)) {
        then();
        return;
    }
    pending = then;
    char q[600];
    snprintf(q, sizeof(q), "%s has unsaved changes. Discard them?", path[0] ? base_name(path) : "This file");
    ui_confirm(win, "Unsaved changes", q, "Discard", discard_answer, 0);
}

static void open_answer(const char *p, void *data) {
    if (p && *p) load(p);
}
static void do_open(void) { ui_prompt(win, "Open", "File name", path[0] ? path : "/", open_answer, 0); }
static void open_clicked(ui_widget *w, void *data) { check_unsaved(do_open); }

static void do_new(void) {
    path[0] = 0;
    ui_textarea_set_text(area, "");
    ui_textarea_set_modified(area, false);
    set_status("New file");
    update_title();
    update_position();
}
static void new_clicked(ui_widget *w, void *data) { check_unsaved(do_new); }

static void do_quit(void) { ui_quit(); }
static bool closing(ui_window *w, void *data) {
    check_unsaved(do_quit);
    return false;
}

static bool keys(ui_window *w, const ui_event *e, void *data) {
    if (!(e->mods & UI_MOD_CTRL)) {
        update_position(); // the cursor may have moved
        return false;
    }
    switch (e->key) {
    case KEY_S:
        if (e->mods & UI_MOD_SHIFT) save_as(0, 0);
        else save(0, 0);
        return true;
    case KEY_O: open_clicked(0, 0); return true;
    case KEY_N: new_clicked(0, 0); return true;
    }
    return false;
}

static void tick(void *data) { update_position(); }

int main(int argc, char **argv) {
    if (ui_init() < 0) return 1;
    win = ui_window_new("Text Editor", 680, 500, UI_RESIZABLE);
    ui_window_on_close(win, closing, 0);
    ui_window_on_key(win, keys, 0);
    ui_widget *root = ui_vbox(0, 0);

    ui_widget *bar = ui_hbox(8, 10);
    ui_box_add(bar, ui_button("New", new_clicked, 0), false);
    ui_box_add(bar, ui_button("Open", open_clicked, 0), false);
    ui_widget *sb = ui_button("Save", save, 0);
    ui_button_set_primary(sb, true);
    ui_box_add(bar, sb, false);
    ui_box_add(bar, ui_button("Save as", save_as, 0), false);
    ui_box_add(root, bar, false);

    area = ui_textarea();
    ui_textarea_set_mono(area, true);
    ui_textarea_on_change(area, changed, 0);
    ui_box_add(root, area, true);

    ui_widget *foot = ui_hbox(8, 8);
    status = ui_label("");
    ui_label_set_color(status, UI_COLOR_TEXT_SECONDARY);
    ui_label_set_style(status, UI_TEXT_SMALL);
    ui_box_add(foot, status, true);
    position = ui_label("Line 1, column 1");
    ui_label_set_color(position, UI_COLOR_TEXT_SECONDARY);
    ui_label_set_style(position, UI_TEXT_SMALL);
    ui_box_add(foot, position, false);
    ui_box_add(root, foot, false);

    ui_window_set_content(win, root);
    if (argc > 1) load(argv[1]);
    else do_new();
    ui_window_show(win);
    ui_widget_focus(area);
    ui_timer_add(250, true, tick, 0); // mouse clicks move the cursor too
    ui_run();
    return 0;
}
