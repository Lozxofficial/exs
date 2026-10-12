// hello [name]
#include <stdio.h>

#ifndef VERSION
#define VERSION "1.1"
#endif

int main(int argc, char **argv) {
    printf("Hello, %s! (hello %s, installed by pkg)\n", argc > 1 ? argv[1] : "world", VERSION);
    return 0;
}
