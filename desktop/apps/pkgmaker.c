// Package Maker: make a package from files on exs and publish it to a
// package server (tools/pkgserver.py). The fields are what .PKGINFO holds;
// each file has the path it installs at under /usr. Building writes
// <Save to>/<name>-<version>.pkg; uploading sends it to the server with the
// token, from a thread so the window keeps working while it waits.
//
//   pkgmaker [dir]   start with a package source directory (dir/PKGINFO and
//                    dir/files/, the layout `pkg create` takes)
//
// Ctrl+O opens a source directory, Ctrl+B builds, Ctrl+U builds and uploads.
#include <errno.h>
#include <exsui.h>
#include <exs/input.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../user/pkg/pkg.h"

static ui_window *win;
static ui_widget *name_box, *version_box, *desc_box, *deps_box, *out_box, *server_box, *token_box;
static ui_widget *files_list, *status, *build_button, *upload_button;
static struct pkg_spec spec;
static char pending_src[512]; // between the two questions of "Add file"
static bool busy;

// stdout reaches the serial log, where the boot test reads it
static void report(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void report(const char *fmt, ...) {
    char msg[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    ui_label_set_text(status, msg);
    printf("pkgmaker: %s\n", msg);
    fflush(stdout);
}

static void show_files(void) {
    ui_list_clear(files_list);
    for (int i = 0; i < spec.nfiles; i++) {
        char dest[300], from[540];
        snprintf(dest, sizeof(dest), "/usr/%s", spec.files[i].dest);
        snprintf(from, sizeof(from), "from %s", spec.files[i].src);
        int k = ui_list_add(files_list, dest, from);
        bool prog = !strncmp(spec.files[i].dest, "bin/", 4);
        ui_list_set_icon(files_list, k, prog ? '>' : '#', prog ? UI_COLOR_ACCENT : UI_COLOR_TEXT_SECONDARY);
    }
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

// --- adding and removing files ------------------------------------------------------------

static void add_to(const char *dest, void *data) {
    if (!dest) return;
    char err[512];
    int before = spec.nfiles;
    if (!pkg_spec_add(&spec, pending_src, dest, err, sizeof(err))) {
        spec.nfiles = before; // keep the list as it was if a folder failed half way
        ui_message(win, "Can't add that", err);
        return;
    }
    show_files();
    report("Added %d file%s", spec.nfiles - before, spec.nfiles - before == 1 ? "" : "s");
}

static void picked_source(const char *path, void *data) {
    if (!path || !*path) return;
    struct stat st;
    if (stat(path, &st) < 0) {
        char msg[600];
        snprintf(msg, sizeof(msg), "%s: %s", path, strerror(errno));
        ui_message(win, "Can't add that", msg);
        return;
    }
    snprintf(pending_src, sizeof(pending_src), "%s", path);
    // a guess at where it belongs: programs in bin/, the rest in share/<package>/
    const char *pkg = ui_textbox_text(name_box)[0] ? ui_textbox_text(name_box) : "mypackage";
    char dest[256];
    if (S_ISDIR(st.st_mode)) snprintf(dest, sizeof(dest), "share/%s", pkg);
    else if ((st.st_mode & 0111) || strstr(path, "/bin/")) snprintf(dest, sizeof(dest), "bin/%s", base_name(path));
    else snprintf(dest, sizeof(dest), "share/%s/%s", pkg, base_name(path));
    ui_prompt(win, "Install as", S_ISDIR(st.st_mode) ? "Put the folder's files under /usr/" : "Install the file as /usr/",
              dest, add_to, 0);
}

static void add_clicked(ui_widget *w, void *data) {
    ui_prompt(win, "Add files", "A file or folder on exs:", pending_src[0] ? pending_src : "/", picked_source, 0);
}

static void remove_clicked(ui_widget *w, void *data) {
    int i = ui_list_selected(files_list);
    if (i < 0 || i >= spec.nfiles) {
        report("Select a file to remove");
        return;
    }
    memmove(&spec.files[i], &spec.files[i + 1], (spec.nfiles - i - 1) * sizeof(*spec.files));
    spec.nfiles--;
    show_files();
    report("Removed one file");
}

// --- opening a source directory ---------------------------------------------------------

static void open_dir(const char *dir) {
    struct pkg_spec loaded;
    char err[512];
    if (!pkg_spec_load(&loaded, dir, err, sizeof(err))) {
        report("Can't open %s: %s", dir, err);
        return;
    }
    pkg_spec_free(&spec);
    spec = loaded;
    ui_textbox_set_text(name_box, spec.name);
    ui_textbox_set_text(version_box, spec.version);
    ui_textbox_set_text(desc_box, spec.description);
    ui_textbox_set_text(deps_box, spec.depends);
    show_files();
    report("Opened %s: %s %s, %d file%s", dir, spec.name, spec.version, spec.nfiles, spec.nfiles == 1 ? "" : "s");
}

static void picked_dir(const char *dir, void *data) {
    if (dir && *dir) open_dir(dir);
}

static void open_clicked(ui_widget *w, void *data) {
    ui_prompt(win, "Open a package source", "Folder with PKGINFO and files/:", "/", picked_dir, 0);
}

// --- building and uploading --------------------------------------------------------------

static int mkdirs(const char *path) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(buf, 0755) < 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    return mkdir(buf, 0755) < 0 && errno != EEXIST ? -1 : 0;
}

// Builds and saves the package; returns it (malloc'd) or 0 after saying why.
static uint8_t *build(size_t *len, char *path, size_t pathlen) {
    snprintf(spec.name, sizeof(spec.name), "%s", ui_textbox_text(name_box));
    snprintf(spec.version, sizeof(spec.version), "%s", ui_textbox_text(version_box));
    snprintf(spec.description, sizeof(spec.description), "%s", ui_textbox_text(desc_box));
    snprintf(spec.depends, sizeof(spec.depends), "%s", ui_textbox_text(deps_box));
    char err[512];
    uint8_t *pkg = pkg_build(&spec, len, err, sizeof(err));
    if (!pkg) {
        report("Can't build: %s", err);
        return 0;
    }
    const char *dir = ui_textbox_text(out_box)[0] ? ui_textbox_text(out_box) : "/";
    snprintf(path, pathlen, "%s%s%s-%s.pkg", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", spec.name, spec.version);
    FILE *f = mkdirs(dir) == 0 ? fopen(path, "w") : 0;
    bool ok = f && fwrite(pkg, 1, *len, f) == *len;
    if (f && fclose(f) != 0) ok = false;
    if (!ok) {
        report("Can't save %s: %s", path, strerror(errno));
        free(pkg);
        return 0;
    }
    return pkg;
}

static void build_clicked(ui_widget *w, void *data) {
    if (busy) return;
    size_t len;
    char path[600];
    uint8_t *pkg = build(&len, path, sizeof(path));
    if (!pkg) return;
    free(pkg);
    report("Built %s (%zu bytes, %d file%s)", path, len, spec.nfiles, spec.nfiles == 1 ? "" : "s");
}

struct upload {
    char url[320], token[256], what[160];
    uint8_t *data;
    size_t len;
    int status;
    char msg[512];
    int pipe[2];
};

static void *upload_thread(void *arg) {
    struct upload *u = arg;
    u->status = http_put(u->url, u->token, u->data, u->len, u->msg, sizeof(u->msg));
    char done = 1;
    write(u->pipe[1], &done, 1);
    return 0;
}

static void set_busy(bool b) {
    busy = b;
    ui_widget_set_enabled(build_button, !b);
    ui_widget_set_enabled(upload_button, !b);
}

static void upload_done(int fd, void *data) {
    struct upload *u = data;
    char c;
    read(fd, &c, 1);
    ui_unwatch_fd(fd);
    close(u->pipe[0]);
    close(u->pipe[1]);
    set_busy(false);
    if (u->status >= 200 && u->status < 300)
        report("Published %s to %s", u->what, u->url);
    else if (u->status == 401 || u->status == 403)
        report("Upload refused (%s): check the token", u->msg);
    else
        report("Upload failed: %s", u->msg);
    free(u->data);
    free(u);
}

static void upload_clicked(ui_widget *w, void *data) {
    if (busy) return;
    const char *server = ui_textbox_text(server_box);
    if (!is_url(server)) {
        report("Give the server as http://host:port");
        return;
    }
    struct upload *u = calloc(1, sizeof(*u));
    char path[600];
    if (!u || !(u->data = build(&u->len, path, sizeof(path)))) {
        free(u);
        return;
    }
    snprintf(u->url, sizeof(u->url), "%s%s", server, server[strlen(server) - 1] == '/' ? "" : "/");
    snprintf(u->token, sizeof(u->token), "%s", ui_textbox_text(token_box));
    snprintf(u->what, sizeof(u->what), "%s %s", spec.name, spec.version);
    pthread_t t;
    if (pipe(u->pipe) < 0 || pthread_create(&t, 0, upload_thread, u) != 0) {
        report("Can't start the upload: %s", strerror(errno));
        free(u->data);
        free(u);
        return;
    }
    pthread_detach(t);
    set_busy(true);
    ui_watch_fd(u->pipe[0], upload_done, u);
    report("Uploading %s to %s...", u->what, server);
}

// --- the window ----------------------------------------------------------------------------

static bool keys(ui_window *w, const ui_event *e, void *data) {
    if (!(e->mods & UI_MOD_CTRL)) return false;
    switch (e->key) {
    case KEY_O: open_clicked(0, 0); return true;
    case KEY_B: build_clicked(0, 0); return true;
    case KEY_U: upload_clicked(0, 0); return true;
    }
    return false;
}

static ui_widget *field(ui_widget *parent, const char *label, const char *placeholder) {
    ui_widget *row = ui_hbox(10, 0);
    ui_widget *l = ui_label(label);
    ui_widget_set_min_size(l, 96, 0);
    ui_box_add(row, l, false);
    ui_widget *box = ui_textbox(placeholder);
    ui_box_add(row, box, true);
    ui_box_add(parent, row, false);
    return box;
}

// The first http:// repository in /etc/pkg/repos, and the token in /etc/pkg/token.
static void read_line_matching(const char *path, bool want_url, char *out, size_t size) {
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *s = line + strspn(line, " \t");
        s[strcspn(s, " \t\r\n")] = 0;
        if (!*s || *s == '#' || (want_url && !is_url(s))) continue;
        snprintf(out, size, "%s", s);
        break;
    }
    fclose(f);
}

int main(int argc, char **argv) {
    if (ui_init() < 0) return 1;
    win = ui_window_new("Package Maker", 640, 600, UI_RESIZABLE);
    ui_window_on_key(win, keys, 0);
    ui_widget *root = ui_vbox(10, 18);

    ui_widget *title = ui_label("Package Maker");
    ui_label_set_style(title, UI_TEXT_LARGE);
    ui_box_add(root, title, false);
    ui_widget *intro = ui_label("Make a package from files on exs and publish it to a package server.");
    ui_label_set_color(intro, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(root, intro, false);

    name_box = field(root, "Name", "hello");
    version_box = field(root, "Version", "1.0");
    desc_box = field(root, "Description", "What it does, in one line");
    deps_box = field(root, "Depends on", "other packages, separated by spaces");

    ui_widget *files_label = ui_label("Files");
    ui_label_set_style(files_label, UI_TEXT_BOLD);
    ui_box_add(root, files_label, false);
    ui_widget *files_row = ui_hbox(10, 0);
    files_list = ui_list();
    ui_box_add(files_row, files_list, true);
    ui_widget *file_buttons = ui_vbox(8, 0);
    ui_box_add(file_buttons, ui_button("Add...", add_clicked, 0), false);
    ui_box_add(file_buttons, ui_button("Remove", remove_clicked, 0), false);
    ui_box_add(file_buttons, ui_button("Open...", open_clicked, 0), false);
    ui_box_add(files_row, file_buttons, false);
    ui_box_add(root, files_row, true);

    ui_box_add(root, ui_separator(), false);
    out_box = field(root, "Save to", "/usr/packages");
    ui_textbox_set_text(out_box, "/usr/packages");
    server_box = field(root, "Server", "http://host:8080");
    token_box = field(root, "Token", "the server's upload token");
    char line[512];
    read_line_matching("/etc/pkg/repos", true, line, sizeof(line));
    ui_textbox_set_text(server_box, line);
    read_line_matching("/etc/pkg/token", false, line, sizeof(line));
    ui_textbox_set_text(token_box, line);

    ui_widget *bottom = ui_hbox(8, 0);
    status = ui_label("Add files, or open a folder made for pkg create");
    ui_label_set_color(status, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(bottom, status, true);
    build_button = ui_button("Build", build_clicked, 0);
    ui_box_add(bottom, build_button, false);
    upload_button = ui_button("Build and upload", upload_clicked, 0);
    ui_button_set_primary(upload_button, true);
    ui_box_add(bottom, upload_button, false);
    ui_box_add(root, bottom, false);

    ui_window_set_content(win, root);
    ui_window_show(win);
    ui_window_set_focus(win, name_box);
    if (argc > 1) open_dir(argv[1]);
    printf("pkgmaker: ready\n");
    fflush(stdout);
    ui_run();
    pkg_spec_free(&spec);
    return 0;
}
