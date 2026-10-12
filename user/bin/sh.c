// exs shell: runs programs from /bin with arguments, quoting and redirection.
//   cmd args...    "quoted words"   > file   >> file   < file
// Built-ins: cd, pwd, exit, help.
#include "../lib/ulib.h"

#define MAX_LINE 1024
#define MAX_ARGS 64

static int last_status;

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
    char line[MAX_LINE], store[MAX_LINE * 2], *words[MAX_ARGS], cwd[256];
    for (;;) {
        if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "?");
        printf("\033[92mexs\033[0m:\033[94m%s\033[0m%s ", cwd, last_status ? "\033[91m$\033[0m" : "$");
        int n = read_line(line, sizeof(line));
        if (n < 0) {
            printf("exit\n");
            return 0;
        }
        int nw = split(line, store, words, MAX_ARGS);
        if (nw) run(words, nw);
    }
}
