// touch file...: create empty files
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_WRONLY | O_CREAT, 0644);
        if (fd < 0) fprintf(stderr, "touch: %s: %s\n", argv[i], strerror(errno)), rc = 1;
        else close(fd);
    }
    return rc;
}
