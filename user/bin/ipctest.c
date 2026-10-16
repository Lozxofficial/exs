// Checks the kernel features the desktop is built on: shared memory, local
// sockets, poll, non-blocking I/O and pseudo-terminals.
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

static void check(int ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

static void test_shm(void) {
    shm_unlink("/ipctest");
    int fd = shm_open("/ipctest", O_RDWR | O_CREAT | O_EXCL, 0600);
    check(fd >= 0, "shm_open creates an object");
    check(ftruncate(fd, 8192) == 0, "ftruncate sizes it");
    unsigned *p = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(p != MAP_FAILED, "mmap MAP_SHARED");
    if (p == MAP_FAILED) return;
    p[0] = 1;
    pid_t pid = fork();
    if (pid == 0) {
        p[0] = 0xC0FFEE; // the parent sees this through the shared page
        p[2047] = 42;
        _exit(0);
    }
    waitpid(pid, 0, 0);
    check(p[0] == 0xC0FFEE && p[2047] == 42, "a child's writes are visible after fork");
    int fd2 = shm_open("/ipctest", O_RDWR, 0);
    unsigned *q = mmap(0, 8192, PROT_READ, MAP_SHARED, fd2, 0);
    check(q != MAP_FAILED && q[0] == 0xC0FFEE, "a second mapping shares the pages");
    unsigned v = 0;
    check(lseek(fd2, 4 * 2047, SEEK_SET) == 4 * 2047 && read(fd2, &v, 4) == 4 && v == 42, "read() sees the mapped data");
    munmap(q, 8192);
    close(fd2);
    check(shm_unlink("/ipctest") == 0, "shm_unlink");
    check(p[2047] == 42, "the mapping outlives the name");
    munmap(p, 8192);
    close(fd);
}

static void test_socket(void) {
    struct sockaddr_un a = {AF_UNIX, "/tmp/ipctest.sock"};
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    check(s >= 0 && bind(s, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(s, 4) == 0, "socket, bind, listen");
    pid_t pid = fork();
    if (pid == 0) {
        int c = socket(AF_UNIX, SOCK_STREAM, 0);
        if (connect(c, (struct sockaddr *)&a, sizeof(a))) _exit(1);
        write(c, "ping", 4);
        char buf[8] = {0};
        int n = read(c, buf, sizeof(buf) - 1);
        _exit(n == 4 && !strcmp(buf, "pong") ? 0 : 2);
    }
    struct pollfd pf = {s, POLLIN, 0};
    check(poll(&pf, 1, 2000) == 1 && (pf.revents & POLLIN), "poll sees a pending connection");
    int c = accept(s, 0, 0);
    check(c >= 0, "accept");
    char buf[8] = {0};
    check(read(c, buf, 4) == 4 && !strcmp(buf, "ping"), "data arrives");
    write(c, "pong", 4);
    int st = -1;
    waitpid(pid, &st, 0);
    check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the reply arrives");
    pf = (struct pollfd){c, POLLIN, 0};
    check(poll(&pf, 1, 1000) == 1 && (pf.revents & POLLHUP) && read(c, buf, 4) == 0, "hang-up is seen");
    close(c);
    close(s);
    int b = socket(AF_UNIX, SOCK_STREAM, 0);
    check(connect(b, (struct sockaddr *)&a, sizeof(a)) < 0 && errno == ECONNREFUSED, "the name goes with the socket");
    close(b);
}

static void test_poll_nonblock(void) {
    int p[2];
    pipe2(p, O_NONBLOCK);
    char c;
    check(read(p[0], &c, 1) < 0 && errno == EAGAIN, "non-blocking read of an empty pipe");
    struct pollfd pf = {p[0], POLLIN, 0};
    check(poll(&pf, 1, 50) == 0, "poll times out");
    write(p[1], "x", 1);
    check(poll(&pf, 1, 50) == 1 && (pf.revents & POLLIN), "poll sees data");
    close(p[0]);
    close(p[1]);
}

static void test_pty(void) {
    int m, s;
    struct winsize ws = {30, 100, 0, 0};
    check(openpty(&m, &s, 0, 0, &ws) == 0, "openpty");
    struct winsize got = {0};
    check(ioctl(s, TIOCGWINSZ, &got) == 0 && got.ws_row == 30 && got.ws_col == 100, "window size");
    pid_t pid = fork();
    if (pid == 0) {
        close(m);
        dup2(s, 0);
        dup2(s, 1);
        dup2(s, 2);
        close(s);
        char line[64];
        int n = read(0, line, sizeof(line) - 1); // canonical: one line
        line[n > 0 ? n : 0] = 0;
        printf("got %s", line);
        fflush(stdout);
        _exit(0);
    }
    close(s);
    write(m, "hello\n", 6);
    char out[256];
    int total = 0, n;
    while (total < (int)sizeof(out) - 1 && (n = read(m, out + total, sizeof(out) - 1 - total)) > 0) total += n;
    out[total] = 0;
    waitpid(pid, 0, 0);
    check(strstr(out, "hello\r\n") != 0, "input is echoed");
    check(strstr(out, "got hello\r\n") != 0, "the program reads a line and its output comes back");
    close(m);
}

int main(void) {
    test_shm();
    test_socket();
    test_poll_nonblock();
    test_pty();
    if (failures) printf("ipctest: %d failed\n", failures);
    else printf("ipctest: all passed\n");
    return failures != 0;
}
