// exs shell: runs programs from /bin with arguments, quoting and redirection.
//   cmd args...    "quoted words"   > file   >> file   < file
// Built-ins: cd, pwd, exit, history, help.
//
// On a terminal it edits lines like fish: arrow keys move and recall history
// (Up searches for entries containing what is typed), and the newest matching
// history entry is suggested in grey; Right or End accepts it. History is
// kept in $HOME/.sh_history.
#include "../lib/ulib.h"

#define MAX_LINE 1024
#define MAX_ARGS 64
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

static int read_line(char *buf, int max) {
    int n = 0;
    while (n < max - 1) {
        char c;
        ssize_t r = read(0, &c, 1);
        if (r <= 0) return n ? n : -1; // ^D on an empty line
        if (c == '\n') break;
        buf[n++] = c;
    }
    buf[n] = 0;
    return n;
}

// Splits line into words stored in `store`; handles "double" and 'single'
// quotes, and makes > >> < separate words.
static int split(const char *line, char *store, char **words, int max) {
    int n = 0;
    const char *r = line;
    char *w = store;
    while (n < max - 1) {
        while (*r == ' ' || *r == '\t') r++;
        if (!*r) break;
        words[n++] = w;
        if (*r == '>' || *r == '<') {
            *w++ = *r++;
            if (r[-1] == '>' && *r == '>') *w++ = *r++;
        } else {
            while (*r && *r != ' ' && *r != '\t' && *r != '>' && *r != '<') {
                if (*r == '"' || *r == '\'') {
                    char q = *r++;
                    while (*r && *r != q) *w++ = *r++;
                    if (*r) r++;
                } else {
                    *w++ = *r++;
                }
            }
        }
        *w++ = 0;
    }
    words[n] = 0;
    return n;
}

static void cmd_help(void) {
    printf("exs shell built-ins:\n"
           "  cd [dir]   change directory      pwd    print it\n"
           "  exit [n]   leave the shell       help   this text\n"
           "  history [text]   list past commands (or ones containing text); history clear\n"
           "Keys: Up/Down search history for what is typed, Right or End accepts the grey\n"
           "suggestion, Ctrl+A/E/K/U/W/L edit like other shells. Start a command with a\n"
           "space to keep it out of history.\n"
           "Programs in /bin:\n ");
    int fd = open("/bin", O_RDONLY | O_DIRECTORY);
    char buf[2048];
    int n;
    while (fd >= 0 && (n = getdents64(fd, buf, sizeof(buf))) > 0) {
        for (int off = 0; off < n;) {
            struct dirent *d = (struct dirent *)(buf + off);
            if (d->d_name[0] != '.') printf(" %s", d->d_name);
            off += d->d_reclen;
        }
    }
    close(fd);
    printf("\nRedirection: cmd > file, cmd >> file, cmd < file\n");
}

static void run(char **words, int n) {
    // pull redirections out of the argument list
    char *in = 0, *out = 0;
    int append = 0, argc = 0;
    char *argv[MAX_ARGS];
    for (int i = 0; i < n; i++) {
        if (!strcmp(words[i], ">") || !strcmp(words[i], ">>") || !strcmp(words[i], "<")) {
            if (i + 1 >= n) {
                dprintf(2, "sh: missing file name after %s\n", words[i]);
                last_status = 2;
                return;
            }
            if (words[i][0] == '<') in = words[i + 1];
            else out = words[i + 1], append = words[i][1] == '>';
            i++;
        } else {
            argv[argc++] = words[i];
        }
    }
    argv[argc] = 0;
    if (!argc) return;

    if (!strcmp(argv[0], "cd")) {
        const char *dir = argc > 1 ? argv[1] : "/";
        if (chdir(dir) < 0) dprintf(2, "cd: %s: %s\n", dir, strerror(errno)), last_status = 1;
        else last_status = 0;
        return;
    }
    if (!strcmp(argv[0], "pwd")) {
        char cwd[256];
        printf("%s\n", getcwd(cwd, sizeof(cwd)) ? cwd : "?");
        return;
    }
    if (!strcmp(argv[0], "exit")) exit(argc > 1 ? atol(argv[1]) : last_status);
    if (!strcmp(argv[0], "help")) {
        cmd_help();
        return;
    }
    if (!strcmp(argv[0], "history")) {
        cmd_history(argc, argv);
        return;
    }

    char path[256];
    if (strchr(argv[0], '/')) snprintf(path, sizeof(path), "%s", argv[0]);
    else snprintf(path, sizeof(path), "/bin/%s", argv[0]);
    struct stat st;
    if (stat(path, &st) < 0) {
        dprintf(2, "sh: %s: command not found\n", argv[0]);
        last_status = 127;
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return;
    }
    if (pid == 0) {
        if (in) {
            int fd = open(in, O_RDONLY);
            if (fd < 0) dprintf(2, "sh: %s: %s\n", in, strerror(errno)), _exit(1);
            dup2(fd, 0);
            close(fd);
        }
        if (out) {
            int fd = open(out, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC));
            if (fd < 0) dprintf(2, "sh: %s: %s\n", out, strerror(errno)), _exit(1);
            dup2(fd, 1);
            close(fd);
        }
        execve(path, argv, environ);
        dprintf(2, "sh: %s: %s\n", path, strerror(errno));
        _exit(126);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status)) {
        last_status = WEXITSTATUS(status);
    } else {
        last_status = 128 + WTERMSIG(status);
        dprintf(2, "sh: %s terminated by signal %d\n", argv[0], WTERMSIG(status));
    }
}

int main(int argc, char **argv) {
    char line[MAX_LINE], store[MAX_LINE * 2], *words[MAX_ARGS], cwd[256], prompt[320];
    struct termios cooked, raw;
    bool tty = tcgetattr(0, &cooked) == 0;
    raw = cooked;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG);
    if (tty) hist_load();
    for (;;) {
        if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "?");
        snprintf(prompt, sizeof(prompt), "\033[92mexs\033[0m:\033[94m%s\033[0m%s ", cwd,
                 last_status ? "\033[91m$\033[0m" : "$");
        int n;
        if (tty) {
            tcsetattr(0, TCSANOW, &raw);
            n = edit_line(line, prompt);
            tcsetattr(0, TCSANOW, &cooked); // programs we run get a normal terminal
        } else {
            printf("%s", prompt);
            n = read_line(line, sizeof(line));
        }
        if (n < 0) {
            printf("exit\n");
            return 0;
        }
        if (tty) {
            hist_add(line);
            hist_save();
        }
        int nw = split(line, store, words, MAX_ARGS);
        if (nw) run(words, nw);
    }
}
