// pid 1: sets up the console as stdin/stdout/stderr, starts the shell and
// keeps it running. As the parent of orphans it also reaps them.
#include <fcntl.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
    int fd = open("/dev/console", O_RDWR);
    if (fd != 0) return 1; // nothing we can even report to
    dup2(0, 1);
    dup2(0, 2);

    char *env[] = {"HOME=/", "PATH=/bin:/usr/bin", "TERM=vt100", 0};
    printf("\033[1mWelcome to exs.\033[0m Type 'help' to see what's here.\n\n");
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
