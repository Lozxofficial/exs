// pid 1: sets up the console as stdin/stdout/stderr, starts the desktop
// (exsd) and, once that has ended or when it can't start, the shell on the
// text console, which it keeps running. As the parent of orphans it also
// reaps them.
//
// Words of the kernel command line (/dev/cmdline) it follows:
//   text   no desktop: straight to the shell on the text console
//   safe   safe mode: what it starts gets EXS_SAFE=1 and a PATH of /bin only,
//          programs from the boot image and none that were installed
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int cmdline_has(const char *want) {
    char line[512];
    int fd = open("/dev/cmdline", O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, line, sizeof(line) - 1);
    close(fd);
    if (n <= 0) return 0;
    line[n] = 0;
    for (char *word = strtok(line, " \n"); word; word = strtok(0, " \n"))
        if (!strcmp(word, want)) return 1;
    return 0;
}

// Waits for the child `pid` to end, reaping orphans meanwhile. Returns its
// wait status, or -1 when there is nothing left to wait for.
static int wait_for(pid_t pid) {
    int status;
    pid_t got;
    while ((got = waitpid(-1, &status, 0)) != pid)
        if (got < 0) return -1;
    return status;
}

// Runs the desktop until it ends, then says on the console why the shell is
// there instead: the user left it (Log out, Ctrl+Alt+Backspace), it could
// not start, or it stopped by itself.
static void desktop(char **env) {
    pid_t d = fork();
    if (d == 0) {
        char *args[] = {"/bin/exsd", 0};
        execve("/bin/exsd", args, env);
        perror("cannot run /bin/exsd");
        _exit(127);
    }
    if (d < 0) {
        perror("fork");
        return;
    }
    int status = wait_for(d);
    if (status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0)
        printf("\n[init: the desktop was closed; 'exsd' starts it again]\n\n");
    else if (status >= 0 && WIFEXITED(status))
        printf("\n[init: the desktop could not start (status %d); 'exsd' tries again]\n\n", WEXITSTATUS(status));
    else
        printf("\n[init: the desktop stopped unexpectedly; 'exsd' starts it again]\n\n");
}

int main(void) {
    int fd = open("/dev/console", O_RDWR);
    if (fd != 0) return 1; // nothing we can even report to
    dup2(0, 1);
    dup2(0, 2);

    char *normal_env[] = {"HOME=/", "PATH=/bin:/usr/bin", "TERM=vt100", 0};
    char *safe_env[] = {"HOME=/", "PATH=/bin", "TERM=vt100", "EXS_SAFE=1", 0};
    int safe = cmdline_has("safe");
    char **env = safe ? safe_env : normal_env;
    if (!cmdline_has("text")) desktop(env);
    printf("\033[1mWelcome to exs.\033[0m Type 'help' to see what's here.\n\n");
    if (safe)
        printf("\033[1;33mSafe mode.\033[0m Installed packages, your settings and the network are left out.\n"
               "The data disk is at /mnt/usr instead of /usr, so what is wrong there can be\n"
               "put right: after 'export PKG_ROOT=/mnt/usr', pkg list and pkg remove work on it.\n\n");
    fflush(stdout);
    for (;;) {
        pid_t sh = fork();
        if (sh == 0) {
            char *args[] = {"/bin/sh", 0};
            execve("/bin/sh", args, env);
            perror("cannot run /bin/sh");
            _exit(127);
        }
        if (sh < 0) {
            perror("fork");
            sleep(1);
            continue;
        }
        wait_for(sh);
        printf("\n[init: shell exited, starting a new one]\n");
        fflush(stdout);
    }
}
