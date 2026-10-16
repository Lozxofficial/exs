// poll/select, sockets, shared memory objects and pseudo-terminals.
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
#include "syscall.h"

int poll(struct pollfd *fds, nfds_t n, int timeout) { return __ret(__sc3(SYS_poll, fds, n, timeout)); }

int select(int n, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *timeout) {
    return __ret(__syscall6(SYS_select, n, (long)rd, (long)wr, (long)ex, (long)timeout, 0));
}

int pipe2(int fds[2], int flags) { return __ret(__sc2(SYS_pipe2, fds, flags)); }

ssize_t readv(int fd, const struct iovec *iov, int n) { return __ret(__sc3(19, fd, iov, n)); }
ssize_t writev(int fd, const struct iovec *iov, int n) { return __ret(__sc3(20, fd, iov, n)); }

int socket(int domain, int type, int protocol) { return __ret(__sc3(SYS_socket, domain, type, protocol)); }
int socketpair(int domain, int type, int protocol, int sv[2]) {
    return __ret(__sc4(SYS_socketpair, domain, type, protocol, sv));
}
int bind(int fd, const struct sockaddr *addr, socklen_t len) { return __ret(__sc3(SYS_bind, fd, addr, len)); }
int listen(int fd, int backlog) { return __ret(__sc2(SYS_listen, fd, backlog)); }
int accept(int fd, struct sockaddr *addr, socklen_t *len) { return __ret(__sc3(SYS_accept, fd, addr, len)); }
int accept4(int fd, struct sockaddr *addr, socklen_t *len, int flags) {
    return __ret(__sc4(SYS_accept4, fd, addr, len, flags));
}
int connect(int fd, const struct sockaddr *addr, socklen_t len) { return __ret(__sc3(SYS_connect, fd, addr, len)); }
ssize_t send(int fd, const void *buf, size_t len, int flags) { return sendto(fd, buf, len, flags, 0, 0); }
ssize_t recv(int fd, void *buf, size_t len, int flags) { return recvfrom(fd, buf, len, flags, 0, 0); }
ssize_t sendto(int fd, const void *buf, size_t len, int flags, const struct sockaddr *to, socklen_t tolen) {
    return __ret(__syscall6(SYS_sendto, fd, (long)buf, len, flags, (long)to, tolen));
}
ssize_t recvfrom(int fd, void *buf, size_t len, int flags, struct sockaddr *from, socklen_t *fromlen) {
    return __ret(__syscall6(SYS_recvfrom, fd, (long)buf, len, flags, (long)from, (long)fromlen));
}
ssize_t sendmsg(int fd, const struct msghdr *msg, int flags) { return __ret(__sc3(SYS_sendmsg, fd, msg, flags)); }
ssize_t recvmsg(int fd, struct msghdr *msg, int flags) { return __ret(__sc3(SYS_recvmsg, fd, msg, flags)); }
int shutdown(int fd, int how) { return __ret(__sc2(SYS_shutdown, fd, how)); }
int getsockname(int fd, struct sockaddr *addr, socklen_t *len) { return __ret(__sc3(SYS_getsockname, fd, addr, len)); }
int getpeername(int fd, struct sockaddr *addr, socklen_t *len) { return __ret(__sc3(SYS_getpeername, fd, addr, len)); }
int setsockopt(int fd, int level, int name, const void *val, socklen_t len) {
    return __ret(__syscall6(SYS_setsockopt, fd, level, name, (long)val, len, 0));
}
int getsockopt(int fd, int level, int name, void *val, socklen_t *len) {
    return __ret(__syscall6(SYS_getsockopt, fd, level, name, (long)val, (long)len, 0));
}

// "/name" -> "/dev/shm/name"
static int shm_path(const char *name, char *out, size_t size) {
    while (*name == '/') name++;
    if (!*name || strchr(name, '/') || strlen(name) + 10 > size) {
        errno = EINVAL;
        return -1;
    }
    strcpy(out, "/dev/shm/");
    strcat(out, name);
    return 0;
}

int shm_open(const char *name, int flags, mode_t mode) {
    char path[300];
    if (shm_path(name, path, sizeof(path))) return -1;
    return open(path, flags, mode);
}

int shm_unlink(const char *name) {
    char path[300];
    if (shm_path(name, path, sizeof(path))) return -1;
    return unlink(path);
}

int posix_openpt(int flags) { return open("/dev/ptmx", flags); }

int openpty(int *master, int *slave, char *name, const struct termios *termp, const struct winsize *winp) {
    int m = open("/dev/ptmx", O_RDWR);
    if (m < 0) return -1;
    int s = ioctl(m, TIOCGPTPEER, O_RDWR);
    if (s < 0) {
        close(m);
        return -1;
    }
    if (name) {
        unsigned n = 0;
        ioctl(m, TIOCGPTN, &n);
        strcpy(name, "/dev/pts/");
        char num[12];
        int i = 0;
        do num[i++] = '0' + n % 10; while (n /= 10);
        char *p = name + strlen(name);
        while (i) *p++ = num[--i];
        *p = 0;
    }
    if (termp) tcsetattr(s, TCSANOW, termp);
    if (winp) ioctl(s, TIOCSWINSZ, winp);
    *master = m;
    *slave = s;
    return 0;
}
