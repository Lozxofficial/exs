// sleep seconds (fractions allowed)
#include <stdlib.h>
#include <time.h>

int main(int argc, char **argv) {
    double s = argc > 1 ? atof(argv[1]) : 1;
    struct timespec ts = {(time_t)s, (long)((s - (time_t)s) * 1e9)};
    nanosleep(&ts, 0);
    return 0;
}
