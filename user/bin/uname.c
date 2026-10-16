// uname [-a | -n | -r | -m]
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

int main(int argc, char **argv) {
    struct utsname u;
    if (uname(&u) < 0) return 1;
    if (argc > 1 && !strcmp(argv[1], "-a"))
        printf("%s %s %s %s %s\n", u.sysname, u.nodename, u.release, u.version, u.machine);
    else if (argc > 1 && !strcmp(argv[1], "-n"))
        printf("%s\n", u.nodename);
    else if (argc > 1 && !strcmp(argv[1], "-r"))
        printf("%s\n", u.release);
    else if (argc > 1 && !strcmp(argv[1], "-m"))
        printf("%s\n", u.machine);
    else
        printf("%s\n", u.sysname);
    return 0;
}
