// which program...: where on $PATH each program is
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv) {
    const char *path = getenv("PATH");
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int found = 0;
        if (strchr(argv[i], '/')) {
            found = access(argv[i], X_OK) == 0;
            if (found) puts(argv[i]);
        } else {
            char dirs[1024];
            snprintf(dirs, sizeof(dirs), "%s", path ? path : "/bin:/usr/bin");
            for (char *save, *dir = strtok_r(dirs, ":", &save); dir && !found; dir = strtok_r(0, ":", &save)) {
                char full[1024];
                struct stat st;
                snprintf(full, sizeof(full), "%s/%s", dir, argv[i]);
                if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
                    puts(full);
                    found = 1;
                }
            }
        }
        if (!found) {
            fprintf(stderr, "which: no %s in %s\n", argv[i], path ? path : "/bin:/usr/bin");
            rc = 1;
        }
    }
    return rc;
}
