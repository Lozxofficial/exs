// hostname: show the machine's name, or set it until the next boot
// (/etc/hostname, written by the build from exs.conf, sets it at boot)
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc > 1) {
        if (sethostname(argv[1], strlen(argv[1])) < 0) {
            perror("hostname");
            return 1;
        }
        return 0;
    }
    char name[256];
    if (gethostname(name, sizeof(name)) < 0) return 1;
    puts(name);
    return 0;
}
