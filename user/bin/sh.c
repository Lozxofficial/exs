// exs shell.
//   cmd args...   "double" and 'single' quotes, $VAR, $?, ~
//   a | b         pipelines
//   a ; b   a && b   a || b
//   > file   >> file   < file   2> file   2>&1
// Built-ins: cd, pwd, exit, export, unset, history, help.
// Usage: sh [-c command | script]
//
// On a terminal it edits lines like fish: arrow keys move and recall history
// (Up searches for entries containing what is typed), and the newest matching
// history entry is suggested in grey; Right or End accepts it. History is
// kept in $HOME/.sh_history.
//
// Before its first prompt an interactive shell runs a startup file, like
// fish's config: the first of $HOME/.shrc, /usr/etc/shrc (on the data disk,
// so it lasts) and /etc/shrc that exists. The /etc/shrc exs ships with runs
// exfetch when it is installed; an empty /usr/etc/shrc turns that off.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define MAX_LINE 1024
#define MAX_ARGS 128
#define HIST_MAX 500

static int last_status;

// --- history ----------------------------------------------------------------------

static char *hist[HIST_MAX]; // oldest first, no duplicates
static int nhist;
static char hist_path[256];

static void hist_save(void) {
    if (!hist_path[0]) return;
    int fd = open(hist_path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) return;
    for (int i = 0; i < nhist; i++) {
        write(fd, hist[i], strlen(hist[i]));
        write(fd, "\n", 1);
    }
    close(fd);
}

// Adds a line as the newest entry; an older copy of it is dropped, like fish.
static void hist_add(const char *line) {
    if (!line[0] || line[0] == ' ') return; // a leading space keeps a command out of history
    for (int i = 0; i < nhist; i++) {
        if (strcmp(hist[i], line)) continue;
        char *same = hist[i];
        memmove(&hist[i], &hist[i + 1], (nhist - i - 1) * sizeof(char *));
        hist[nhist - 1] = same;
        return;
    }
    if (nhist == HIST_MAX) {
        free(hist[0]);
        memmove(&hist[0], &hist[1], (HIST_MAX - 1) * sizeof(char *));
        nhist--;
    }
    hist[nhist++] = strdup(line);
}

static void hist_load(void) {
    const char *home = getenv("HOME");
    snprintf(hist_path, sizeof(hist_path), "%s/.sh_history", home && *home && strcmp(home, "/") ? home : "");
    int fd = open(hist_path, O_RDONLY);
    if (fd < 0) return;
    char buf[4096], line[MAX_LINE];
    int len = 0;
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\n') {
                line[len] = 0;
                hist_add(line);
                len = 0;
            } else if (len < MAX_LINE - 1) {
                line[len++] = buf[i];
            }
        }
    }
    close(fd);
}

static void cmd_history(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "clear")) {
        for (int i = 0; i < nhist; i++) free(hist[i]);
        nhist = 0;
        hist_save();
        return;
    }
    const char *term = argc > 1 ? argv[1] : ""; // history [text]: entries containing text
    for (int i = nhist - 1; i >= 0; i--)
        if (strstr(hist[i], term)) printf("%s\n", hist[i]);
}

// --- line editor ------------------------------------------------------------------

static struct ed {
    char buf[MAX_LINE];
    int len, pos;
    const char *prompt;
    int prompt_w, cols;
    int row;                 // terminal row of the cursor, counted from the prompt's row
    const char *suggestion;  // history entry that extends buf, or 0
    char search[MAX_LINE];   // what was typed when Up was first pressed
    int search_idx;          // history index being shown; nhist when not searching
} ed;

static char out[MAX_LINE * 4];
static int out_len;

static void put(const char *s, int n) {
    if (out_len + n > (int)sizeof(out)) {
        write(1, out, out_len);
        out_len = 0;
    }
    memcpy(out + out_len, s, n);
    out_len += n;
}
static void puts_(const char *s) { put(s, strlen(s)); }
static void putf(const char *fmt, int v) {
    char tmp[16];
    put(tmp, snprintf(tmp, sizeof(tmp), fmt, v));
}
static void flush(void) {
    write(1, out, out_len);
    out_len = 0;
}

// Visible width of a string with ANSI escape sequences in it.
static int visible_width(const char *s) {
    int w = 0;
    while (*s) {
        if (*s == 0x1B) {
            s++;
            if (*s == '[') s++;
            while (*s && !(*s >= 0x40 && *s <= 0x7E)) s++;
            if (*s) s++;
        } else {
            w++, s++;
        }
    }
    return w;
}

static void suggest(void) {
    ed.suggestion = 0;
    if (!ed.len || ed.search_idx != nhist) return;
    for (int i = nhist - 1; i >= 0; i--) {
        if ((int)strlen(hist[i]) > ed.len && !strncmp(hist[i], ed.buf, ed.len)) {
            ed.suggestion = hist[i];
            return;
        }
    }
}

// Redraws prompt, line and suggestion, then puts the cursor at ed.pos.
// Works for lines that wrap over several terminal rows.
static void redraw(bool show_suggestion) {
    if (ed.row > 0) putf("\033[%dA", ed.row);
    puts_("\r\033[J");
    puts_(ed.prompt);
    put(ed.buf, ed.len);
    int end = ed.prompt_w + ed.len;
    if (show_suggestion && ed.suggestion) {
        const char *rest = ed.suggestion + ed.len;
        puts_("\033[90m");
        puts_(rest);
        puts_("\033[0m");
        end += strlen(rest);
    }
    // At an exact multiple of the width terminals disagree on where the
    // cursor is; print a space and return so both end up on the next row.
    if (end && end % ed.cols == 0) puts_(" \r");
    int end_row = end / ed.cols, at = ed.prompt_w + ed.pos;
    int row = at / ed.cols;
    if (end_row > row) putf("\033[%dA", end_row - row);
    putf("\033[%dG", at % ed.cols + 1);
    ed.row = row;
    flush();
}

static void set_line(const char *s) {
    ed.len = ed.pos = strlen(s);
    memcpy(ed.buf, s, ed.len);
}

static void end_search(void) { ed.search_idx = nhist; }

// Up (dir -1) and Down (dir +1): step through history entries containing
// what was typed before the first Up, skipping ones equal to the current line.
static void history_step(int dir) {
    if (ed.search_idx == nhist) {
        if (dir > 0) return;
        memcpy(ed.search, ed.buf, ed.len);
        ed.search[ed.len] = 0;
    }
    ed.buf[ed.len] = 0;
    for (int i = ed.search_idx + dir; i >= 0 && i < nhist; i += dir) {
        if (strstr(hist[i], ed.search) && strcmp(hist[i], ed.buf)) {
            ed.search_idx = i;
            set_line(hist[i]);
            return;
        }
    }
    if (dir > 0) { // past the newest match: back to what was typed
        ed.search_idx = nhist;
        set_line(ed.search);
    }
}

static void insert(char c) {
    if (ed.len >= MAX_LINE - 1) return;
    memmove(ed.buf + ed.pos + 1, ed.buf + ed.pos, ed.len - ed.pos);
    ed.buf[ed.pos++] = c;
    ed.len++;
}

static void delete_at(int at, int n) {
    memmove(ed.buf + at, ed.buf + at + n, ed.len - at - n);
    ed.len -= n;
}

static void accept_suggestion(void) {
    if (ed.suggestion) set_line(ed.suggestion);
}

enum { K_NONE, K_UP, K_DOWN, K_RIGHT, K_LEFT, K_HOME, K_END, K_DELETE };

// Decodes ESC [ ... and ESC O ... sequences from arrow and editing keys.
static int read_escape(void) {
    char c;
    if (read(0, &c, 1) != 1 || (c != '[' && c != 'O')) return K_NONE;
    int param = 0;
    for (;;) {
        if (read(0, &c, 1) != 1) return K_NONE;
        if (c >= '0' && c <= '9') param = param * 10 + (c - '0');
        else if (c != ';') break;
    }
    switch (c) {
    case 'A': return K_UP;
    case 'B': return K_DOWN;
    case 'C': return K_RIGHT;
    case 'D': return K_LEFT;
    case 'H': return K_HOME;
    case 'F': return K_END;
    case '~':
        if (param == 1 || param == 7) return K_HOME;
        if (param == 4 || param == 8) return K_END;
        if (param == 3) return K_DELETE;
    }
    return K_NONE;
}

// Reads a line with editing and history. Returns its length, or -1 for ^D
// on an empty line.
static int edit_line(char *line, const char *prompt) {
    struct winsize ws;
    ed.cols = ioctl(0, TIOCGWINSZ, &ws) == 0 && ws.ws_col ? ws.ws_col : 80;
    ed.prompt = prompt;
    ed.prompt_w = visible_width(prompt) % ed.cols;
    ed.len = ed.pos = ed.row = 0;
    ed.suggestion = 0;
    end_search();
    redraw(true);
    for (;;) {
        char c;
        if (read(0, &c, 1) != 1) return -1;
        int key = K_NONE;
        if (c == 0x1B) {
            key = read_escape();
            if (key == K_NONE) continue;
        }
        if (key != K_UP && key != K_DOWN) end_search();
        switch (key) {
        case K_UP: history_step(-1); break;
        case K_DOWN: history_step(1); break;
        case K_LEFT:
            if (ed.pos > 0) ed.pos--;
            break;
        case K_RIGHT:
            if (ed.pos < ed.len) ed.pos++;
            else accept_suggestion();
            break;
        case K_HOME: ed.pos = 0; break;
        case K_END:
            if (ed.pos < ed.len) ed.pos = ed.len;
            else accept_suggestion();
            break;
        case K_DELETE:
            if (ed.pos < ed.len) delete_at(ed.pos, 1);
            break;
        case K_NONE:
            switch (c) {
            case '\n':
            case '\r':
                ed.pos = ed.len;
                redraw(false); // the suggestion disappears once the line is entered
                write(1, "\n", 1);
                memcpy(line, ed.buf, ed.len);
                line[ed.len] = 0;
                return ed.len;
            case 0x03: // ^C: abandon the line
                ed.pos = ed.len;
                redraw(false);
                write(1, "^C\n", 3);
                line[0] = 0;
                return 0;
            case 0x04: // ^D: exit on an empty line, otherwise delete
                if (!ed.len) {
                    write(1, "\n", 1);
                    return -1;
                }
                if (ed.pos < ed.len) delete_at(ed.pos, 1);
                break;
            case '\b':
            case 0x7F:
                if (ed.pos > 0) delete_at(--ed.pos, 1);
                break;
            case 0x01: ed.pos = 0; break; // ^A
            case 0x05:                    // ^E
                if (ed.pos < ed.len) ed.pos = ed.len;
                else accept_suggestion();
                break;
            case 0x02: // ^B
                if (ed.pos > 0) ed.pos--;
                break;
            case 0x06: // ^F, like fish: forward or accept the suggestion
                if (ed.pos < ed.len) ed.pos++;
                else accept_suggestion();
                break;
            case 0x0B: ed.len = ed.pos; break; // ^K: kill to end of line
            case 0x15:                         // ^U: kill to start of line
                delete_at(0, ed.pos);
                ed.pos = 0;
                break;
            case 0x17: { // ^W: delete the word before the cursor
                int p = ed.pos;
                while (p > 0 && ed.buf[p - 1] == ' ') p--;
                while (p > 0 && ed.buf[p - 1] != ' ') p--;
                delete_at(p, ed.pos - p);
                ed.pos = p;
                break;
            }
            case 0x0C: // ^L: clear the screen
                puts_("\033[2J\033[H");
                ed.row = 0;
                break;
            default:
                if ((uint8_t)c >= ' ' || c == '\t') insert(c == '\t' ? ' ' : c);
            }
        }
        suggest();
        redraw(true);
    }
}

static int read_line(FILE *in, char *buf, int max) {
    if (!fgets(buf, max, in)) return -1;
    size_t n = strlen(buf);
    if (n && buf[n - 1] == '\n') buf[--n] = 0;
    return n;
}

// --- parsing ----------------------------------------------------------------------

enum tok { T_WORD, T_PIPE, T_AND, T_OR, T_SEMI, T_IN, T_OUT, T_APPEND, T_ERR, T_ERR_TO_OUT, T_END };

struct token {
    enum tok type;
    char *text; // T_WORD only, in the word store
};

static char store[MAX_LINE * 4];
static size_t store_len;

static void store_put(char c) {
    if (store_len < sizeof(store) - 1) store[store_len++] = c;
}

static void store_str(const char *s) {
    while (*s) store_put(*s++);
}

// Expands $NAME, ${NAME} and $? at *p into the word store.
static void expand_var(const char **p) {
    const char *r = *p + 1;
    char name[64];
    int n = 0;
    if (*r == '?') {
        char num[16];
        snprintf(num, sizeof(num), "%d", last_status);
        store_str(num);
        *p = r + 1;
        return;
    }
    bool brace = *r == '{';
    if (brace) r++;
    while ((*r == '_' || (*r >= 'a' && *r <= 'z') || (*r >= 'A' && *r <= 'Z') || (n && *r >= '0' && *r <= '9')) &&
           n < 63)
        name[n++] = *r++;
    name[n] = 0;
    if (brace && *r == '}') r++;
    if (!n) { // a lone '$'
        store_put('$');
        *p = *p + 1;
        return;
    }
    const char *v = getenv(name);
    if (v) store_str(v);
    *p = r;
}

// Splits a line into tokens. Returns the count, or -1 on a syntax error.
static int tokenize(const char *r, struct token *toks, int max) {
    int n = 0;
    store_len = 0;
    while (n < max - 1) {
        while (*r == ' ' || *r == '\t') r++;
        if (!*r || *r == '#') break;
        struct token *t = &toks[n++];
        t->text = 0;
        if (r[0] == '|' && r[1] == '|') t->type = T_OR, r += 2;
        else if (r[0] == '&' && r[1] == '&') t->type = T_AND, r += 2;
        else if (*r == '|') t->type = T_PIPE, r++;
        else if (*r == ';') t->type = T_SEMI, r++;
        else if (*r == '<') t->type = T_IN, r++;
        else if (r[0] == '>' && r[1] == '>') t->type = T_APPEND, r += 2;
        else if (*r == '>') t->type = T_OUT, r++;
        else if (!strncmp(r, "2>&1", 4)) t->type = T_ERR_TO_OUT, r += 4;
        else if (r[0] == '2' && r[1] == '>') t->type = T_ERR, r += 2;
        else {
            t->type = T_WORD;
            t->text = store + store_len;
            if (*r == '~' && (r[1] == '/' || !r[1] || r[1] == ' ')) {
                const char *home = getenv("HOME");
                store_str(home ? home : "/");
                r++;
            }
            while (*r && !strchr(" \t|;<>&", *r)) {
                if (*r == '\'') {
                    for (r++; *r && *r != '\''; r++) store_put(*r);
                    if (!*r) return -1;
                    r++;
                } else if (*r == '"') {
                    for (r++; *r && *r != '"';) {
                        if (*r == '$') expand_var(&r);
                        else if (*r == '\\' && (r[1] == '"' || r[1] == '\\' || r[1] == '$')) store_put(r[1]), r += 2;
                        else store_put(*r++);
                    }
                    if (!*r) return -1;
                    r++;
                } else if (*r == '$') {
                    expand_var(&r);
                } else if (*r == '\\' && r[1]) {
                    store_put(r[1]);
                    r += 2;
                } else {
                    store_put(*r++);
                }
            }
            store_put(0);
        }
    }
    toks[n].type = T_END;
    return n;
}

// --- running commands ------------------------------------------------------------

struct cmd {
    char *argv[MAX_ARGS];
    int argc;
    char *in, *out, *err;
    bool append, err_to_out;
};

static void cmd_help(void) {
    printf("exs shell built-ins:\n"
           "  cd [dir]   change directory      pwd            print it\n"
           "  exit [n]   leave the shell       help           this text\n"
           "  export NAME=value                unset NAME\n"
           "  history [text]   list past commands (or ones containing text); history clear\n"
           "Combine commands with  a | b   a ; b   a && b   a || b\n"
           "Redirect with  > file  >> file  < file  2> file  2>&1\n"
           "Keys: Up/Down search history for what is typed, Right or End accepts the grey\n"
           "suggestion, Ctrl+A/E/K/U/W/L edit like other shells. Start a command with a\n"
           "space to keep it out of history.\n"
           "Programs in $PATH:\n");
    const char *path = getenv("PATH");
    char dirs[512];
    snprintf(dirs, sizeof(dirs), "%s", path ? path : "/bin");
    for (char *save, *dir = strtok_r(dirs, ":", &save); dir; dir = strtok_r(0, ":", &save)) {
        DIR *d = opendir(dir);
        if (!d) continue;
        printf(" %s:", dir);
        for (struct dirent *e; (e = readdir(d));)
            if (e->d_name[0] != '.') printf(" %s", e->d_name);
        closedir(d);
        printf("\n");
    }
}

// Finds a program in $PATH; returns false if there is none.
static bool find_program(const char *name, char *out, size_t size) {
    struct stat st;
    if (strchr(name, '/')) {
        snprintf(out, size, "%s", name);
        return stat(out, &st) == 0;
    }
    const char *path = getenv("PATH");
    char dirs[512];
    snprintf(dirs, sizeof(dirs), "%s", path ? path : "/bin:/usr/bin");
    for (char *save, *dir = strtok_r(dirs, ":", &save); dir; dir = strtok_r(0, ":", &save)) {
        snprintf(out, size, "%s/%s", dir, name);
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) return true;
    }
    return false;
}

// Built-ins; returns true if argv[0] was one (its status in last_status).
static bool builtin(struct cmd *c) {
    char **argv = c->argv;
    int argc = c->argc;
    if (!strcmp(argv[0], "cd")) {
        const char *dir = argc > 1 ? argv[1] : getenv("HOME") ? getenv("HOME") : "/";
        last_status = chdir(dir) < 0;
        if (last_status) fprintf(stderr, "cd: %s: %s\n", dir, strerror(errno));
        return true;
    }
    if (!strcmp(argv[0], "pwd")) {
        char cwd[256];
        printf("%s\n", getcwd(cwd, sizeof(cwd)) ? cwd : "?");
        last_status = 0;
        return true;
    }
    if (!strcmp(argv[0], "exit")) exit(argc > 1 ? atoi(argv[1]) : last_status);
    if (!strcmp(argv[0], "help")) {
        cmd_help();
        last_status = 0;
        return true;
    }
    if (!strcmp(argv[0], "history")) {
        cmd_history(argc, argv);
        last_status = 0;
        return true;
    }
    if (!strcmp(argv[0], "export")) {
        last_status = 0;
        for (int i = 1; i < argc; i++) {
            char *eq = strchr(argv[i], '=');
            if (!eq) continue;
            *eq = 0;
            setenv(argv[i], eq + 1, 1);
        }
        return true;
    }
    if (!strcmp(argv[0], "unset")) {
        for (int i = 1; i < argc; i++) unsetenv(argv[i]);
        last_status = 0;
        return true;
    }
    return false;
}

static void redirect(struct cmd *c) {
    struct {
        const char *path;
        int fd, flags;
    } r[] = {
        {c->in, 0, O_RDONLY},
        {c->out, 1, O_WRONLY | O_CREAT | (c->append ? O_APPEND : O_TRUNC)},
        {c->err, 2, O_WRONLY | O_CREAT | O_TRUNC},
    };
    for (int i = 0; i < 3; i++) {
        if (!r[i].path) continue;
        int fd = open(r[i].path, r[i].flags, 0644);
        if (fd < 0) {
            fprintf(stderr, "sh: %s: %s\n", r[i].path, strerror(errno));
            _exit(1);
        }
        dup2(fd, r[i].fd);
        close(fd);
    }
    if (c->err_to_out) dup2(1, 2);
}

// Interactive shells run each pipeline in its own process group and make it
// the terminal's foreground group, so Ctrl+C interrupts the pipeline and not
// the shell.
static bool job_control;

// Runs one pipeline of n commands; sets last_status from the last one.
static void run_pipeline(struct cmd *cmds, int n) {
    if (n == 1 && cmds[0].argc && !cmds[0].in && !cmds[0].out && !cmds[0].err && builtin(&cmds[0])) return;
    fflush(stdout);
    pid_t pids[16], pgid = 0;
    int prev_read = -1, started = 0; // a failed pipe or fork stops the pipeline: wait only for what ran
    for (int i = 0; i < n; i++) {
        int fds[2] = {-1, -1};
        if (i + 1 < n && pipe(fds) < 0) {
            perror("sh: pipe");
            last_status = 1;
            break;
        }
        pid_t pid = fork();
        if (pid < 0) {
            perror("sh: fork");
            last_status = 1;
            if (fds[0] >= 0) close(fds[0]), close(fds[1]);
            break;
        }
        if (pid == 0) {
            if (job_control) {
                setpgid(0, pgid);
                signal(SIGINT, SIG_DFL);
                signal(SIGQUIT, SIG_DFL);
            }
            if (prev_read >= 0) dup2(prev_read, 0), close(prev_read);
            if (fds[1] >= 0) dup2(fds[1], 1), close(fds[1]), close(fds[0]);
            redirect(&cmds[i]);
            if (!cmds[i].argc) _exit(0);
            if (builtin(&cmds[i])) {
                fflush(stdout);
                _exit(last_status);
            }
            char path[512];
            if (!find_program(cmds[i].argv[0], path, sizeof(path))) {
                fprintf(stderr, "sh: %s: command not found\n", cmds[i].argv[0]);
                _exit(127);
            }
            execve(path, cmds[i].argv, environ);
            fprintf(stderr, "sh: %s: %s\n", path, strerror(errno));
            _exit(126);
        }
        pids[started++] = pid;
        if (job_control) {
            if (!pgid) pgid = pid;
            setpgid(pid, pgid); // the child does it too: whichever runs first
        }
        if (prev_read >= 0) close(prev_read);
        if (fds[1] >= 0) close(fds[1]);
        prev_read = fds[0];
    }
    if (prev_read >= 0) close(prev_read);
    if (job_control && pgid) tcsetpgrp(0, pgid);
    for (int i = 0; i < started; i++) {
        int status = 0;
        if (waitpid(pids[i], &status, 0) < 0) continue;
        if (i + 1 < n) continue; // also when the pipeline stopped early: last_status stays 1
        if (WIFEXITED(status)) {
            last_status = WEXITSTATUS(status);
        } else {
            last_status = 128 + WTERMSIG(status);
            if (WTERMSIG(status) == SIGINT) fputc('\n', stderr); // the ^C on screen says it all
            else if (WTERMSIG(status) != SIGPIPE)
                fprintf(stderr, "sh: %s: %s\n", cmds[i].argv[0], strsignal(WTERMSIG(status)));
        }
    }
    if (job_control && pgid) tcsetpgrp(0, getpgrp());
}

// Runs one pipeline (no ; && || inside), expanding variables now so that
// earlier commands on the line (export) are seen.
static void run_segment(const char *text) {
    static struct token toks[MAX_ARGS * 2];
    int nt = tokenize(text, toks, MAX_ARGS * 2);
    if (nt < 0) {
        fprintf(stderr, "sh: unterminated quote\n");
        last_status = 2;
        return;
    }
    struct cmd cmds[16];
    int ncmd = 0;
    memset(&cmds[0], 0, sizeof(cmds[0]));
    for (int i = 0; i < nt; i++) {
        struct token *t = &toks[i];
        struct cmd *c = &cmds[ncmd];
        switch (t->type) {
        case T_WORD:
            if (c->argc < MAX_ARGS - 1) c->argv[c->argc++] = t->text;
            break;
        case T_IN:
        case T_OUT:
        case T_APPEND:
        case T_ERR:
            if (toks[i + 1].type != T_WORD) {
                fprintf(stderr, "sh: missing file name after redirection\n");
                last_status = 2;
                return;
            }
            if (t->type == T_IN) c->in = toks[i + 1].text;
            else if (t->type == T_ERR) c->err = toks[i + 1].text;
            else c->out = toks[i + 1].text, c->append = t->type == T_APPEND;
            i++;
            break;
        case T_ERR_TO_OUT: c->err_to_out = true; break;
        case T_PIPE:
            if (!c->argc || ncmd == 15) {
                fprintf(stderr, "sh: syntax error near |\n");
                last_status = 2;
                return;
            }
            memset(&cmds[++ncmd], 0, sizeof(cmds[0]));
            break;
        default: break;
        }
    }
    struct cmd *last = &cmds[ncmd];
    last->argv[last->argc] = 0;
    int count = ncmd + (last->argc || last->in || last->out ? 1 : 0);
    if (count) run_pipeline(cmds, count);
}

// Runs a whole line: pipelines joined by ; && ||, split outside quotes.
static void run_line(const char *line) {
    char seg[MAX_LINE];
    int n = 0;
    char quote = 0;
    enum tok joiner = T_SEMI; // how the next pipeline connects to the previous one
    for (const char *r = line;; r++) {
        enum tok sep = T_END;
        if (*r && quote) {
            if (*r == quote) quote = 0;
        } else if (*r == '\'' || *r == '"') {
            quote = *r;
        } else if (*r == '\\' && r[1]) {
            if (n < MAX_LINE - 2) seg[n++] = *r;
            r++;
        } else if (*r == ';') {
            sep = T_SEMI;
        } else if (r[0] == '&' && r[1] == '&') {
            sep = T_AND;
        } else if (r[0] == '|' && r[1] == '|') {
            sep = T_OR;
        } else if (*r == '#' && (r == line || r[-1] == ' ')) {
            break; // comment
        }
        if (*r && sep == T_END) {
            if (n < MAX_LINE - 1) seg[n++] = *r;
            continue;
        }
        seg[n] = 0;
        bool go = joiner == T_SEMI || (joiner == T_AND && last_status == 0) || (joiner == T_OR && last_status != 0);
        if (go) run_segment(seg);
        n = 0;
        if (!*r) break;
        joiner = sep;
        if (sep != T_SEMI) r++; // two-character operator
    }
    if (n) { // a trailing comment cut the line short
        seg[n] = 0;
        bool go = joiner == T_SEMI || (joiner == T_AND && last_status == 0) || (joiner == T_OR && last_status != 0);
        if (go) run_segment(seg);
    }
}

static void run_file(FILE *in) {
    char line[MAX_LINE];
    while (read_line(in, line, sizeof(line)) >= 0) run_line(line);
}

// Runs the first startup file there is (see the top of this file).
static void run_startup(void) {
    const char *home = getenv("HOME");
    char user_rc[256];
    snprintf(user_rc, sizeof(user_rc), "%s/.shrc", home && *home && strcmp(home, "/") ? home : "");
    const char *files[] = {user_rc, "/usr/etc/shrc", "/etc/shrc"};
    for (int i = 0; i < 3; i++) {
        FILE *f = fopen(files[i], "r");
        if (!f) continue;
        run_file(f);
        fclose(f);
        break;
    }
    last_status = 0; // a startup file that ends in a failed test leaves the prompt as it was
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "-c")) {
        run_line(argv[2]);
        return last_status;
    }
    if (argc > 1) {
        FILE *f = fopen(argv[1], "r");
        if (!f) {
            fprintf(stderr, "sh: %s: %s\n", argv[1], strerror(errno));
            return 127;
        }
        run_file(f);
        return last_status;
    }
    char line[MAX_LINE], cwd[256], prompt[320];
    struct termios cooked, raw;
    bool tty = tcgetattr(0, &cooked) == 0;
    raw = cooked;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG);
    if (tty) {
        hist_load();
        job_control = setpgid(0, 0) == 0;
        signal(SIGINT, SIG_IGN);
        signal(SIGQUIT, SIG_IGN);
        run_startup();
    }
    for (;;) {
        if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "?");
        snprintf(prompt, sizeof(prompt), "\033[92mexs\033[0m:\033[94m%s\033[0m%s ", cwd,
                 last_status ? "\033[91m$\033[0m" : "$");
        int n;
        fflush(stdout);
        if (tty) {
            tcsetattr(0, TCSANOW, &raw);
            n = edit_line(line, prompt);
            tcsetattr(0, TCSANOW, &cooked); // programs we run get a normal terminal
        } else {
            n = read_line(stdin, line, sizeof(line));
        }
        if (n < 0) {
            printf("exit\n");
            return 0;
        }
        if (tty) {
            hist_add(line);
            hist_save();
        }
        run_line(line);
    }
}
