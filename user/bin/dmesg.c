// dmesg: prints the kernel's messages since boot (/proc/kmsg), the last 64 KiB.
// To keep them on a machine without a network: dmesg > /mnt/<disk>/dmesg.txt
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    int fd = open("/proc/kmsg", O_RDONLY);
    if (fd < 0) {
        perror("dmesg: /proc/kmsg");
        return 1;
    }
    char buf[4096];
    long n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) write(1, buf, n);
    close(fd);
    return 0;
}
