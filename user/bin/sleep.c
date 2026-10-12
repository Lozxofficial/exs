#include "../lib/ulib.h"

int main(int argc, char **argv) {
    sleep(argc > 1 ? atol(argv[1]) : 1);
    return 0;
}
