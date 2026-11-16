// Files: browse folders, open files in the text editor, and make, rename
// or delete files and folders.
#include <dirent.h>
#include <errno.h>
#include <exsui.h>
#include <exs/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

struct entry {
    char name[256];
    bool dir;
    long size;
};

static ui_window *win;
static ui_widget *path_box, *list, *status, *up_button;
static char cwd[512] = "/";
static struct entry *entries;
static int nentries;

static int by_kind_then_name(const void *a, const void *b) {
    const struct entry *x = a, *y = b;
    if (x->dir != y->dir) return x->dir ? -1 : 1;
    return strcasecmp(x->name, y->name);
}

static void join(char *out, size_t n, const char *dir, const char *name) {
    snprintf(out, n, "%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", name);
}

static void human_size(long n, char *out, size_t len) {
    if (n < 1024) snprintf(out, len, "%ld B", n);
    else if (n < 1024 * 1024) snprintf(out, len, "%.1f KiB", n / 1024.0);
    else snprintf(out, len, "%.1f MiB", n / (1024.0 * 1024));
}

static void set_status(const char *s) { ui_label_set_text(status, s); }

static bool load(const char *path) {
    char real[512];
    if (!realpath(path, real)) {
        char msg[600];
        snprintf(msg, sizeof(msg), "Can't open %s: %s", path, strerror(errno));
        set_status(msg);
        return false;
    }
    DIR *d = opendir(real);
    if (!d) {
        char msg[600];
        snprintf(msg, sizeof(msg), "Can't open %s: %s", real, strerror(errno));
        set_status(msg);
        return false;
    }
    snprintf(cwd, sizeof(cwd), "%s", real);
    free(entries);
    entries = 0;
    nentries = 0;
    int cap = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (nentries == cap) {
            cap = cap ? cap * 2 : 32;
            entries = realloc(entries, cap * sizeof(*entries));
        }
        struct entry *e = &entries[nentries++];
        snprintf(e->name, sizeof(e->name), "%s", de->d_name);
        char full[800];
        join(full, sizeof(full), cwd, e->name);
        struct stat st;
        e->dir = de->d_type == DT_DIR;
        e->size = 0;
        if (stat(full, &st) == 0) {
            e->dir = S_ISDIR(st.st_mode);
            e->size = st.st_size;
        }
    }
    closedir(d);
    qsort(entries, nentries, sizeof(*entries), by_kind_then_name);

    ui_list_clear(list);
    for (int i = 0; i < nentries; i++) {
        char detail[32] = "";
        if (!entries[i].dir) human_size(entries[i].size, detail, sizeof(detail));
        int k = ui_list_add(list, entries[i].name, detail);
        const char *dot = strrchr(entries[i].name, '.');
        uint32_t icon = entries[i].dir ? HEX(0xF59E0B) : dot && !strcmp(dot, ".c") ? HEX(0x3B82F6) : HEX(0x94A3B8);
        ui_list_set_icon(list, k, entries[i].dir ? UI_ICON_FOLDER : UI_ICON_FILE, icon);
    }
    ui_textbox_set_text(path_box, cwd);
    ui_widget_set_enabled(up_button, strcmp(cwd, "/") != 0);
    char title[600], msg[64];
    snprintf(title, sizeof(title), "%s - Files", cwd);
    ui_window_set_title(win, title);
    snprintf(msg, sizeof(msg), "%d item%s", nentries, nentries == 1 ? "" : "s");
    set_status(msg);
    return true;
}

static void reload(void) {
    int sel = ui_list_selected(list);
    load(cwd);
    if (sel >= 0 && sel < nentries) ui_list_set_selected(list, sel);
}

static struct entry *selected(void) {
    int i = ui_list_selected(list);
    return i >= 0 && i < nentries ? &entries[i] : 0;
}

static void go_up(ui_widget *w, void *data) {
    char p[600];
    join(p, sizeof(p), cwd, "..");
    load(p);
}

static void go_path(ui_widget *w, void *data) { load(ui_textbox_text(path_box)); }

static void activate(ui_widget *w, void *data) {
    struct entry *e = selected();
    if (!e) return;
    char full[800];
    join(full, sizeof(full), cwd, e->name);
    if (e->dir) {
        load(full);
        return;
    }
    char cmd[820];
    snprintf(cmd, sizeof(cmd), "edit '%s'", full);
    ui_launch(cmd);
    char msg[300];
    snprintf(msg, sizeof(msg), "Opened %s in the text editor", e->name);
    set_status(msg);
}

static void selection_changed(ui_widget *w, void *data) {
    struct entry *e = selected();
    if (!e) return;
    char msg[400], size[32];
    if (e->dir) snprintf(msg, sizeof(msg), "%s: folder", e->name);
    else {
        human_size(e->size, size, sizeof(size));
        snprintf(msg, sizeof(msg), "%s: %s (%ld bytes)", e->name, size, e->size);
    }
    set_status(msg);
}

static void report(int r, const char *what) {
    if (r == 0) {
        reload();
        return;
    }
    char msg[400];
    // EPERM: the kernel protects the built-in apps in /apps
    if (errno == EPERM) snprintf(msg, sizeof(msg), "%s: this is part of exs and can't be changed or removed.", what);
    else snprintf(msg, sizeof(msg), "%s: %s", what, strerror(errno));
    fprintf(stderr, "files: %s\n", msg);
    ui_message(win, "Files", msg);
}

static void made_folder(const char *name, void *data) {
    if (!name || !*name) return;
    char full[800];
    join(full, sizeof(full), cwd, name);
    report(mkdir(full, 0755), "Can't make the folder");
}

static void new_folder(ui_widget *w, void *data) { ui_prompt(win, "New folder", "Folder name", "", made_folder, 0); }

static void made_file(const char *name, void *data) {
    if (!name || !*name) return;
    char full[800];
    join(full, sizeof(full), cwd, name);
    FILE *f = fopen(full, "a");
    if (f) fclose(f);
    report(f ? 0 : -1, "Can't make the file");
}

static void new_file(ui_widget *w, void *data) { ui_prompt(win, "New file", "File name", "", made_file, 0); }

static void renamed(const char *name, void *data) {
    struct entry *e = selected();
    if (!name || !*name || !e) return;
    char from[800], to[800];
    join(from, sizeof(from), cwd, e->name);
    join(to, sizeof(to), cwd, name);
    report(rename(from, to), "Can't rename");
}

static void rename_clicked(ui_widget *w, void *data) {
    struct entry *e = selected();
    if (e) ui_prompt(win, "Rename", "New name", e->name, renamed, 0);
}

static void delete_answer(bool yes, void *data) {
    struct entry *e = selected();
    if (!yes || !e) return;
    char full[800];
    join(full, sizeof(full), cwd, e->name);
    report(e->dir ? rmdir(full) : unlink(full), "Can't delete");
}

static void delete_clicked(ui_widget *w, void *data) {
    struct entry *e = selected();
    if (!e) return;
    char q[400];
    snprintf(q, sizeof(q), "Delete %s \"%s\"? This can't be undone.", e->dir ? "the folder" : "the file", e->name);
    ui_confirm(win, "Delete", q, "Delete", delete_answer, 0);
}

static void open_terminal(ui_widget *w, void *data) {
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "cd '%s' && terminal", cwd);
    ui_launch(cmd);
}

static bool keys(ui_window *w, const ui_event *e, void *data) {
    if (e->key == KEY_BACKSPACE && e->mods & UI_MOD_ALT) return go_up(0, 0), true;
    if (e->key == KEY_F5) return reload(), true;
    if (e->key == KEY_DELETE && ui_list_selected(list) >= 0) return delete_clicked(0, 0), true;
    if (e->key == KEY_F2) return rename_clicked(0, 0), true;
    return false;
}

static ui_widget *tool(const char *text, ui_widget_fn fn) { return ui_button(text, fn, 0); }

int main(int argc, char **argv) {
    if (ui_init() < 0) return 1;
    win = ui_window_new("Files", 620, 460, UI_RESIZABLE);
    ui_widget *root = ui_vbox(10, 14);

    ui_widget *bar = ui_hbox(8, 0);
    up_button = tool("Up", go_up);
    ui_box_add(bar, up_button, false);
    path_box = ui_textbox("Path");
    ui_textbox_on_enter(path_box, go_path, 0);
    ui_box_add(bar, path_box, true);
    ui_box_add(root, bar, false);

    list = ui_list();
    ui_list_on_activate(list, activate, 0);
    ui_list_on_select(list, selection_changed, 0);
    ui_box_add(root, list, true);

    ui_widget *actions = ui_hbox(8, 0);
    ui_box_add(actions, tool("New folder", new_folder), false);
    ui_box_add(actions, tool("New file", new_file), false);
    ui_box_add(actions, tool("Rename", rename_clicked), false);
    ui_box_add(actions, tool("Delete", delete_clicked), false);
    ui_box_add(actions, ui_spacer(), true);
    ui_box_add(actions, tool("Terminal here", open_terminal), false);
    ui_box_add(root, actions, false);

    status = ui_label("");
    ui_label_set_color(status, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(root, status, false);

    ui_window_set_content(win, root);
    ui_window_on_key(win, keys, 0);
    if (!load(argc > 1 ? argv[1] : "/")) load("/");
    ui_window_show(win);
    ui_widget_focus(list);
    fprintf(stderr, "files: ready\n");
    ui_run();
    return 0;
}
