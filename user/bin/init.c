// pid 1: sets up the console as stdin/stdout/stderr, starts the shell and
// keeps it running. As the parent of orphans it also reaps them.
//
// In safe mode ("safe" on the kernel command line, /dev/cmdline) the shell
// gets EXS_SAFE=1 and a PATH of /bin only: programs from the boot image, none
// that were installed.
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int safe_mode(void) {
    char line[512];
    int fd = open("/dev/cmdline", O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, line, sizeof(line) - 1);
    close(fd);
    if (n <= 0) return 0;
    line[n] = 0;
    for (char *word = strtok(line, " \n"); word; word = strtok(0, " \n"))
        if (!strcmp(word, "safe")) return 1;
    return 0;
}

int main(void) {
    int fd = open("/dev/console", O_RDWR);
    if (fd != 0) return 1; // nothing we can even report to
    dup2(0, 1);
    dup2(0, 2);

    char *normal_env[] = {"HOME=/", "PATH=/bin:/usr/bin", "TERM=vt100", 0};
    char *safe_env[] = {"HOME=/", "PATH=/bin", "TERM=vt100", "EXS_SAFE=1", 0};
    int safe = safe_mode();
    char **env = safe ? safe_env : normal_env;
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
        int status;
        pid_t pid;
        while ((pid = waitpid(-1, &status, 0)) != sh) {
            if (pid < 0) break;
        }
        printf("\n[init: shell exited, starting a new one]\n");
        fflush(stdout);
    }
}
