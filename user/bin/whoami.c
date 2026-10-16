// whoami: the current user's name (exs has one user, root)
#include <stdio.h>
#include <unistd.h>

int main(void) {
    puts(getuid() == 0 ? "root" : "user");
    return 0;
}
