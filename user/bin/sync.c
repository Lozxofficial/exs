// sync: have every disk write out what it still holds in its own cache
#include <unistd.h>

int main(void) {
    sync();
    return 0;
}
