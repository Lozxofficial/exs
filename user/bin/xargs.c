// xargs [-n max] [command [args...]]: run a command with words from standard input
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int run(char **argv) {
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        execvp(argv[0], argv);
        fprintf(stderr, "xargs: %s: command not found\n", argv[0]);
        _exit(127);
    }
    int status;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// the next word from stdin; quotes group words, backslash escapes
static char *word(void) {
    static char buf[4096];
    int c, n = 0, quote = 0;
    while ((c = getchar()) != EOF && (c == ' ' || c == '\t' || c == '\n')) {}
    if (c == EOF) return 0;
    for (; c != EOF; c = getchar()) {
        if (quote) {
            if (c == quote) quote = 0;
            else if (n < 4095) buf[n++] = (char)c;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '\\') {
            if ((c = getchar()) == EOF) break;
            if (n < 4095) buf[n++] = (char)c;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            break;
        } else if (n < 4095) {
            buf[n++] = (char)c;
        }
    }
    buf[n] = 0;
    return strdup(buf);
}

int main(int argc, char **argv) {
    int max = 1000, opt;
    while ((opt = getopt(argc, argv, "n:")) != -1) {
        if (opt != 'n') return 2;
        max = atoi(optarg);
        if (max < 1) max = 1;
    }
    char *echo[] = {"echo", 0};
    char **cmd = optind < argc ? argv + optind : echo;
    int ncmd = optind < argc ? argc - optind : 1;
    char **args = malloc((ncmd + max + 1) * sizeof(char *));
    memcpy(args, cmd, ncmd * sizeof(char *));
    int rc = 0, n = 0, ran = 0;
    for (char *w; (w = word());) {
        args[ncmd + n++] = w;
        if (n == max) {
            args[ncmd + n] = 0;
            if (run(args)) rc = 123;
            while (n) free(args[ncmd + --n]);
            ran = 1;
        }
    }
    if (n || !ran) {
        args[ncmd + n] = 0;
        if (run(args)) rc = 123;
    }
    return rc;
}
