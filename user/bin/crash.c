// crash: dereferences a null pointer, to show the kernel stops just this program
#include <stdio.h>

int main(void) {
    printf("about to touch address 0...\n");
    fflush(stdout);
    volatile int *p = 0;
    *p = 42;
    return 0;
}
