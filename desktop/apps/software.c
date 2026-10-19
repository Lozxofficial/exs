// Software: the packages pkg can install, with the installed ones and the
// ones that have an update marked. Search them by name or description,
// install, update or remove the selected one (Enter or a double click
// installs or updates it). It runs pkg and shows what pkg says.
#include <exsui.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAXPKG 256

enum state { AVAILABLE, INSTALLED, DEPENDENCY, UPDATE };
static const char *state_text[] = {"Not installed", "Installed", "Installed as a dependency", "Update available"};

struct package {
    char name[64], version[32], description[256];
    enum state state;
};

static struct package pkgs[MAXPKG];
static int npkgs;
static int shown[MAXPKG], nshown; // indices of the packages in the list, in order
enum filter { ALL, ONLY_INSTALLED, ONLY_UPDATES };
static enum filter filter;

static ui_window *win;
static ui_widget *search, *list, *filter_buttons[3], *refresh_button;
static ui_widget *name_label, *version_label, *state_label, *desc_label;
static ui_widget *install_button, *remove_button, *log_area, *status;

// --- running pkg --------------------------------------------------------------------------

typedef void (*done_fn)(int status);
static struct {
    pid_t pid;
    int fd;
    char *out; // everything it printed
    size_t len, cap;
    bool to_log; // also show it in the log
    done_fn done;
} job = {.pid = -1};
static char log_text[16384];

static void set_busy(bool busy);

static void append_log(const char *s, size_t n) {
    size_t len = strlen(log_text);
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\033') { // colours: ESC [ ... letter
            while (i < n && !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) i++;
            continue;
        }
        if (s[i] == '\r') continue;
        if (len + 1 >= sizeof(log_text)) { // keep the newer half
            memmove(log_text, log_text + sizeof(log_text) / 2, len - sizeof(log_text) / 2);
            len -= sizeof(log_text) / 2;
        }
        log_text[len++] = s[i];
    }
    log_text[len] = 0;
    ui_textarea_set_text(log_area, log_text);
    ui_textarea_scroll_to_end(log_area);
}

static void job_output(int fd, void *data) {
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n > 0) {
        if (job.len + n + 1 > job.cap) {
            job.cap = (job.len + n + 1) * 2;
            job.out = realloc(job.out, job.cap);
        }
        memcpy(job.out + job.len, buf, n);
        job.len += n;
        job.out[job.len] = 0;
        if (job.to_log) append_log(buf, n);
        return;
    }
    ui_unwatch_fd(fd);
    close(fd);
    int st = 0;
    waitpid(job.pid, &st, 0);
    job.pid = -1;
    set_busy(false);
    job.done(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
}

// Runs cmd with sh, its output going to job.out (and the log if to_log), then done.
static bool run(const char *cmd, bool to_log, done_fn done) {
    if (job.pid >= 0) return false;
    int p[2];
    if (pipe(p) < 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return false;
    }
    if (pid == 0) {
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, 0);
        dup2(p[1], 1);
        dup2(p[1], 2);
        for (int fd = 3; fd < 64; fd++) close(fd);
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    close(p[1]);
    job.pid = pid;
    job.fd = p[0];
    job.len = 0;
    if (job.out) job.out[0] = 0;
    job.to_log = to_log;
    job.done = done;
    ui_watch_fd(p[0], job_output, 0);
    set_busy(true);
    if (to_log) {
        append_log("$ ", 2);
        append_log(cmd, strlen(cmd));
        append_log("\n", 1);
    }
    return true;
}

// --- the package list -----------------------------------------------------------------------

static struct package *selected(void) {
    int i = ui_list_selected(list);
    return i >= 0 && i < nshown ? &pkgs[shown[i]] : 0;
}

static void show_details(void) {
    struct package *p = selected();
    bool busy = job.pid >= 0;
    if (!p) {
        ui_label_set_text(name_label, "No package selected");
        ui_label_set_text(version_label, "");
        ui_label_set_text(state_label, "");
        ui_label_set_text(desc_label, "Pick a package from the list to see what it is.");
        ui_button_set_text(install_button, "Install");
        ui_widget_set_enabled(install_button, false);
        ui_widget_set_enabled(remove_button, false);
        return;
    }
    char buf[96];
    ui_label_set_text(name_label, p->name);
    snprintf(buf, sizeof(buf), "Version %s", p->version);
    ui_label_set_text(version_label, buf);
    ui_label_set_text(state_label, state_text[p->state]);
    ui_label_set_color(state_label, p->state == UPDATE ? HEX(0xB45309) : p->state == AVAILABLE ? 0 : HEX(0x047857));
    ui_label_set_text(desc_label, p->description[0] ? p->description : "No description.");
    ui_button_set_text(install_button, p->state == UPDATE ? "Update" : "Install");
    ui_widget_set_enabled(install_button, !busy && (p->state == AVAILABLE || p->state == UPDATE));
    ui_widget_set_enabled(remove_button, !busy && p->state != AVAILABLE);
}

static bool contains(const char *h, const char *n) {
    size_t len = strlen(n);
    for (; *h; h++)
        if (!strncasecmp(h, n, len)) return true;
    return !len;
}

static bool matches(const struct package *p, const char *q) {
    if (filter == ONLY_INSTALLED && p->state == AVAILABLE) return false;
    if (filter == ONLY_UPDATES && p->state != UPDATE) return false;
    return contains(p->name, q) || contains(p->description, q);
}

static void fill_list(const char *keep) {
    const char *q = ui_textbox_text(search);
    ui_list_clear(list);
    nshown = 0;
    int sel = -1;
    for (int i = 0; i < npkgs; i++) {
        struct package *p = &pkgs[i];
        if (!matches(p, q)) continue;
        const char *detail = p->state == AVAILABLE ? p->version : p->state == UPDATE ? "update"
                           : p->state == DEPENDENCY ? "dependency" : "installed";
        int k = ui_list_add(list, p->name, detail);
        uint32_t color = p->state == UPDATE ? HEX(0xF59E0B) : p->state == AVAILABLE ? HEX(0x6B7280) : HEX(0x10B981);
        ui_list_set_icon(list, k, p->name[0] >= 'a' && p->name[0] <= 'z' ? p->name[0] - 32 : p->name[0], color);
        if (keep && !strcmp(p->name, keep)) sel = nshown;
        shown[nshown++] = i;
    }
    if (sel >= 0) ui_list_set_selected(list, sel);
    show_details();
    char buf[96];
    int updates = 0, installed = 0;
    for (int i = 0; i < npkgs; i++) {
        updates += pkgs[i].state == UPDATE;
        installed += pkgs[i].state != AVAILABLE;
    }
    snprintf(buf, sizeof(buf), "%d packages, %d installed, %d with an update", npkgs, installed, updates);
    ui_label_set_text(status, buf);
}

static struct package *find(const char *name) {
    for (int i = 0; i < npkgs; i++)
        if (!strcmp(pkgs[i].name, name)) return &pkgs[i];
    return 0;
}

static char keep_name[64];

// Lines of `pkg -p list -a; pkg -p list`: name, version, state and description.
static void loaded(int st) {
    npkgs = 0;
    for (char *line = job.out ? job.out : "", *next; *line; line = next) {
        next = line + strcspn(line, "\n");
        if (*next) *next++ = 0;
        char *f[4] = {line, 0, 0, 0};
        for (int k = 1; k < 4 && f[k - 1]; k++) {
            char *tab = strchr(f[k - 1], '\t');
            if (tab) *tab = 0, f[k] = tab + 1;
        }
        if (!f[3] || !f[0][0]) continue;
        enum state s = !strcmp(f[2], "update") ? UPDATE : !strcmp(f[2], "dependency") ? DEPENDENCY
                     : !strcmp(f[2], "installed") ? INSTALLED : AVAILABLE;
        struct package *p = find(f[0]);
        if (p) { // in a repository and installed: the second list says how it was installed
            if (s == DEPENDENCY && p->state == INSTALLED) p->state = DEPENDENCY;
            continue;
        }
        if (npkgs == MAXPKG) continue;
        p = &pkgs[npkgs++];
        snprintf(p->name, sizeof(p->name), "%s", f[0]);
        snprintf(p->version, sizeof(p->version), "%s", f[1]);
        snprintf(p->description, sizeof(p->description), "%s", f[3]);
        p->state = s;
    }
    fill_list(keep_name[0] ? keep_name : 0);
    printf("software: loaded %d packages\n", npkgs);
    fflush(stdout);
}

static void reload(void) {
    struct package *p = selected();
    snprintf(keep_name, sizeof(keep_name), "%s", p ? p->name : "");
    if (!run("pkg -p list -a; pkg -p list", false, loaded)) return;
    ui_label_set_text(status, "Reading the package lists...");
}

// --- actions --------------------------------------------------------------------------------

static char action_name[64], action_verb[16];

static void action_done(int st) {
    printf("software: %s %s %s\n", action_verb, action_name, st == 0 ? "done" : "failed");
    fflush(stdout);
    if (st != 0) ui_message(win, "Software", "pkg could not do it: its messages are in the log at the bottom.");
    reload();
}

static void act(const char *verb, const char *args) {
    struct package *p = selected();
    if (!p) return;
    char cmd[160];
    snprintf(cmd, sizeof(cmd), "pkg -y %s %s", args, p->name);
    snprintf(action_name, sizeof(action_name), "%s", p->name);
    snprintf(action_verb, sizeof(action_verb), "%s", verb);
    run(cmd, true, action_done);
}

static void install(void) {
    struct package *p = selected();
    if (!p || (p->state != AVAILABLE && p->state != UPDATE)) return;
    act(p->state == UPDATE ? "update" : "install", "install");
}

static void install_clicked(ui_widget *w, void *data) { install(); }

static void remove_answer(bool yes, void *data) {
    if (yes) act("remove", "remove");
}

static void remove_clicked(ui_widget *w, void *data) {
    struct package *p = selected();
    if (!p) return;
    char q[160];
    snprintf(q, sizeof(q), "Remove %s and the files it installed?", p->name);
    ui_confirm(win, "Remove package", q, "Remove", remove_answer, 0);
}

static void set_busy(bool busy) {
    ui_widget_set_enabled(refresh_button, !busy);
    show_details();
    if (busy) ui_label_set_text(status, "Working...");
}

// --- the window -----------------------------------------------------------------------------

static void searched(ui_widget *w, void *data) { fill_list(0); }

static void search_enter(ui_widget *w, void *data) { // the first match, ready for Enter to install it
    if (!nshown) return;
    ui_list_set_selected(list, 0);
    show_details();
    ui_widget_focus(list);
}

static void picked(ui_widget *w, void *data) { show_details(); }
static void activated(ui_widget *w, void *data) { install(); }
static void refresh_clicked(ui_widget *w, void *data) { reload(); }

static void filter_clicked(ui_widget *w, void *data) {
    filter = (enum filter)(long)data;
    for (int i = 0; i < 3; i++) ui_button_set_primary(filter_buttons[i], i == (int)filter);
    struct package *p = selected();
    fill_list(p ? p->name : 0);
}

static bool keys(ui_window *w, const ui_event *e, void *data) {
    if ((e->mods & UI_MOD_CTRL) && (e->ch == 'f' - 'a' + 1 || e->ch == 'f')) {
        ui_widget_focus(search);
        return true;
    }
    if ((e->mods & UI_MOD_CTRL) && (e->ch == 'r' - 'a' + 1 || e->ch == 'r')) {
        reload();
        return true;
    }
    return false;
}

int main(void) {
    if (ui_init() < 0) return 1;
    win = ui_window_new("Software", 720, 520, UI_RESIZABLE);
    ui_widget *root = ui_vbox(10, 14);

    ui_widget *top = ui_hbox(8, 0);
    search = ui_textbox("Search packages");
    ui_textbox_on_change(search, searched, 0);
    ui_textbox_on_enter(search, search_enter, 0);
    ui_box_add(top, search, true);
    static const char *names[] = {"All", "Installed", "Updates"};
    for (long i = 0; i < 3; i++) {
        filter_buttons[i] = ui_button(names[i], filter_clicked, (void *)i);
        ui_button_set_primary(filter_buttons[i], i == 0);
        ui_box_add(top, filter_buttons[i], false);
    }
    refresh_button = ui_button("Refresh", refresh_clicked, 0);
    ui_box_add(top, refresh_button, false);
    ui_box_add(root, top, false);

    ui_widget *mid = ui_hbox(14, 0);
    list = ui_list();
    ui_list_on_select(list, picked, 0);
    ui_list_on_activate(list, activated, 0);
    ui_box_add(mid, list, true);
    ui_widget *side = ui_vbox(6, 0);
    ui_widget_set_min_size(side, 250, 0);
    name_label = ui_label("");
    ui_label_set_style(name_label, UI_TEXT_LARGE);
    ui_box_add(side, name_label, false);
    version_label = ui_label("");
    ui_label_set_color(version_label, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(side, version_label, false);
    state_label = ui_label("");
    ui_label_set_style(state_label, UI_TEXT_BOLD);
    ui_box_add(side, state_label, false);
    desc_label = ui_label("");
    ui_label_set_wrap(desc_label, true);
    ui_box_add(side, desc_label, false);
    ui_box_add(side, ui_spacer(), true);
    ui_widget *buttons = ui_hbox(8, 0);
    install_button = ui_button("Install", install_clicked, 0);
    ui_button_set_primary(install_button, true);
    ui_box_add(buttons, install_button, true);
    remove_button = ui_button("Remove", remove_clicked, 0);
    ui_box_add(buttons, remove_button, true);
    ui_box_add(side, buttons, false);
    ui_box_add(mid, side, false);
    ui_box_add(root, mid, true);

    log_area = ui_textarea();
    ui_textarea_set_mono(log_area, true);
    ui_textarea_set_readonly(log_area, true);
    ui_widget_set_min_size(log_area, 0, 110);
    ui_box_add(root, log_area, false);
    status = ui_label("");
    ui_label_set_color(status, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(root, status, false);

    ui_window_set_content(win, root);
    ui_window_on_key(win, keys, 0);
    ui_window_show(win);
    ui_window_set_focus(win, search);
    show_details();
    reload();
    printf("software: ready\n");
    fflush(stdout);
    ui_run();
    return 0;
}
