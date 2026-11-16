// strace program [args...]: run a program with every system call it makes
// logged to the console, as "[tid] number(arguments) = result"
#include <exs.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: strace program [args...]\n");
        return 2;
    }
    exs_trace(1);
    execvp(argv[1], argv + 1);
    exs_trace(0);
    perror(argv[1]);
    return 127;
}
