// hostname: the machine's name
#include <stdio.h>
#include <unistd.h>

int main(void) {
    char name[256];
    if (gethostname(name, sizeof(name)) < 0) return 1;
    puts(name);
    return 0;
}
