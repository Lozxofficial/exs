#include "../lib/ulib.h"

int main(int argc, char **argv) {
    int rc = 0;
    for (int i = 1; i < argc; i++)
        if (unlink(argv[i]) < 0) dprintf(2, "rm: %s: %s\n", argv[i], strerror(errno)), rc = 1;
    return rc;
}
