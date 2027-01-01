/* SO_RCVLOWAT of a TCP connection of the loopback: the values it takes and
   what it does to SO_RCVBUF; how poll, epoll, SIGIO and reads wait for its
   bytes, and what ends a read that sleeps under it: the mark's bytes, its
   time, an urgent byte, the end of the input, a reset. Times are told only
   as whether a call waited. In a network namespace of its own (so as
   root), whose lo it brings up.

   Left out, as the emulator differs there (docs/guide/limitations.md): the
   option on a socket that is not connected, on a listener and on a UDP
   socket, which Linux takes, and a peek under a mark. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char bytes[4096];
static long result(long r) { return r < 0 ? -errno : r; }
static long set(int fd, int name, int value) {
    return result(setsockopt(fd, SOL_SOCKET, name, &value, sizeof value));
}
static int get(int fd, int name) {
    int value = -99;
    socklen_t size = sizeof value;
    return getsockopt(fd, SOL_SOCKET, name, &value, &size) < 0 ? -errno : value;
}
static long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static int ready(int fd) {
    struct pollfd p = {.fd = fd, .events = POLLIN | POLLRDHUP};
    return poll(&p, 1, 0) < 0 ? -errno : p.revents;
}
static int queued(int fd) {
    int n = -1;
    ioctl(fd, FIONREAD, &n);
    return n;
}
static volatile sig_atomic_t signals;
static void count(int n) { (void)n, signals++; }
static int listener(int family, struct sockaddr_storage *name, socklen_t *size) {
    struct sockaddr_in *v4 = (void *)name;
    struct sockaddr_in6 *v6 = (void *)name;
    memset(name, 0, sizeof *name);
    name->ss_family = (sa_family_t)family;
    if (family == AF_INET) v4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    else v6->sin6_addr = in6addr_loopback;
    *size = family == AF_INET ? sizeof *v4 : sizeof *v6;
    int l = socket(family, SOCK_STREAM, 0);
    bind(l, (void *)name, *size);
    listen(l, 8);
    getsockname(l, (void *)name, size);
    return l;
}
/* A connection: end[0] reads what end[1] sends. */
static void pair(int family, int end[2]) {
    struct sockaddr_storage name;
    socklen_t size;
    int l = listener(family, &name, &size), one = 1;
    end[1] = socket(family, SOCK_STREAM, 0);
    if (connect(end[1], (void *)&name, size) < 0) printf("connect=%d\n", -errno);
    end[0] = accept(l, NULL, NULL);
    setsockopt(end[1], IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    close(l);
}
static void both(const int end[2]) { close(end[0]), close(end[1]); }
static void patience(int fd, int ms) {
    struct timeval t = {ms / 1000, ms % 1000 * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
}
/* A receive, and whether it waited. */
static void timed(const char *what, int fd, size_t len, int flags) {
    static char into[4096];
    long start = now_ms();
    long r = result(recv(fd, into, len, flags));
    printf("%s: %ld%s\n", what, r, now_ms() - start >= 90 ? ", waited" : "");
}

static void values(int family) {
    static const int tried[] = {-5, -1, 0, 1, 1000, 0x7fffffff};
    int end[2];
    pair(family, end);
    printf("family %d: lowat %d", family, get(end[0], SO_RCVLOWAT));
    printf(", the sender's %d\n", get(end[1], SO_RCVLOWAT));
    for (size_t i = 0; i < sizeof tried / sizeof *tried; i++) {
        printf("  %d: %ld,", tried[i], set(end[0], SO_RCVLOWAT, tried[i]));
        /* The largest is half of net.ipv4.tcp_rmem's. */
        if (get(end[0], SO_RCVLOWAT) > 1000000) printf("the largest\n");
        else printf("%d\n", get(end[0], SO_RCVLOWAT));
    }
    both(end);
    /* What it does to the buffer, and a buffer set to it. */
    pair(family, end);
    int same = get(end[0], SO_RCVBUF);
    set(end[0], SO_RCVLOWAT, 1000);
    printf("  buffer of 1000 grew=%d", get(end[0], SO_RCVBUF) != same);
    set(end[0], SO_RCVLOWAT, 1000000);
    printf(", of 1000000 to %d", get(end[0], SO_RCVBUF));
    set(end[0], SO_RCVBUF, 10000);
    printf(", set to 20000: lowat %d", get(end[0], SO_RCVLOWAT));
    set(end[0], SO_RCVLOWAT, 1000000);
    printf(" then %d", get(end[0], SO_RCVLOWAT));
    printf(", buffer %d\n", get(end[0], SO_RCVBUF));
    both(end);
}

static void low_water(int family) {
    int end[2];
    pair(family, end);
    printf("low water, family %d: set %ld\n", family, set(end[0], SO_RCVLOWAT, 100));
    patience(end[0], 100);
    int e = epoll_create1(0), t = epoll_create1(0);
    struct epoll_event want = {.events = EPOLLIN}, got;
    epoll_ctl(e, EPOLL_CTL_ADD, end[0], &want);
    want.events = EPOLLIN | EPOLLET;
    epoll_ctl(t, EPOLL_CTL_ADD, end[0], &want);
    send(end[1], bytes, 50, 0);
    printf("50 came: poll %#x", ready(end[0]));
    printf(" queued %d", queued(end[0]));
    printf(" epoll %d", epoll_wait(e, &got, 1, 0));
    printf(" edge %d\n", epoll_wait(t, &got, 1, 0));
    timed("read of 40", end[0], 40, 0);
    timed("read of 200", end[0], 200, 0);
    timed("read of 200 of none", end[0], 200, 0);
    send(end[1], bytes, 50, 0);
    timed("read of all 60 of 50", end[0], 60, MSG_WAITALL);
    send(end[1], bytes, 99, 0);
    printf("99 came: poll %#x", ready(end[0]));
    printf(" epoll %d", epoll_wait(e, &got, 1, 0));
    printf(" edge %d\n", epoll_wait(t, &got, 1, 0));
    send(end[1], bytes, 1, 0);
    printf("100 came: poll %#x", ready(end[0]));
    printf(" epoll %d", epoll_wait(e, &got, 1, 0));
    printf(" edge %d", epoll_wait(t, &got, 1, 0));
    printf(" again %d\n", epoll_wait(t, &got, 1, 0));
    send(end[1], bytes, 1, 0);
    printf("101 came: edge %d\n", epoll_wait(t, &got, 1, 0));
    timed("read of 200, not waiting", end[0], 200, MSG_DONTWAIT);
    /* Lowered, or raised, while bytes wait. */
    send(end[1], bytes, 50, 0);
    printf("50 came: edge %d", epoll_wait(t, &got, 1, 0));
    set(end[0], SO_RCVLOWAT, 10);
    printf(" lowered: poll %#x", ready(end[0]));
    printf(" edge %d", epoll_wait(t, &got, 1, 0));
    set(end[0], SO_RCVLOWAT, 60);
    printf(" raised: poll %#x", ready(end[0]));
    printf(" epoll %d", epoll_wait(e, &got, 1, 0));
    set(end[0], SO_RCVLOWAT, 50);
    printf(" back: edge %d\n", epoll_wait(t, &got, 1, 0));
    set(end[0], SO_RCVLOWAT, 100);
    timed("read of 200, not waiting", end[0], 200, MSG_DONTWAIT);
    /* SIGIO. */
    signal(SIGIO, count);
    fcntl(end[0], F_SETOWN, getpid());
    fcntl(end[0], F_SETFL, O_ASYNC);
    signals = 0;
    send(end[1], bytes, 99, 0);
    printf("SIGIO: 99 came %d", signals);
    send(end[1], bytes, 1, 0);
    printf(", 100 %d", signals);
    set(end[0], SO_RCVLOWAT, 30);
    printf(", lowered %d\n", signals);
    fcntl(end[0], F_SETFL, 0);
    timed("read of 200, not waiting", end[0], 200, MSG_DONTWAIT);
    /* At an urgent byte not read inline, one byte more. */
    set(end[0], SO_RCVLOWAT, 3);
    send(end[1], "X", 1, MSG_OOB);
    send(end[1], "ab", 2, 0);
    printf("at the mark: poll %#x", ready(end[0]));
    send(end[1], "c", 1, 0);
    printf(" and one more %#x\n", ready(end[0]));
    timed("read of 200, not waiting", end[0], 200, MSG_DONTWAIT);
    /* Its end, with fewer. */
    set(end[0], SO_RCVLOWAT, 100);
    send(end[1], bytes, 30, 0);
    printf("30 came: poll %#x", ready(end[0]));
    shutdown(end[1], SHUT_WR);
    printf(" and the end: poll %#x\n", ready(end[0]));
    timed("read of 200", end[0], 200, 0);
    timed("read at the end", end[0], 200, 0);
    close(e), close(t);
    both(end);

    /* A mark its buffer cannot hold. */
    pair(family, end);
    set(end[0], SO_RCVLOWAT, 1000000);
    set(end[0], SO_RCVBUF, 10000);
    fcntl(end[1], F_SETFL, O_NONBLOCK);
    printf("mark %d", get(end[0], SO_RCVLOWAT));
    printf(" past its buffer: %#x", ready(end[0]));
    for (int i = 0; i < 2000 && !(ready(end[0]) & POLLIN); i++)
        if (send(end[1], bytes, sizeof bytes, 0) < 0) usleep(1000);
    printf(", full: %#x", ready(end[0]));
    printf(" fewer=%d\n", queued(end[0]) < 1000000);
    both(end);
}

/* From another process, 150 ms from now: sends `a` bytes, and 150 ms later
   `b` more, or for -1 an urgent byte, or for -2 the end. */
static pid_t later(int fd, size_t a, int b) {
    fflush(stdout);
    pid_t child = fork();
    if (child) return child;
    usleep(150000);
    send(fd, bytes, a, 0);
    usleep(150000);
    if (b > 0) send(fd, bytes, (size_t)b, 0);
    if (b == -1) send(fd, "X", 1, MSG_OOB);
    if (b == -2) shutdown(fd, SHUT_WR);
    _exit(0);
}
/* A read that sleeps: what it gives, whether it took as long as both of
   `later`'s steps, and whether it took `time` ms, its socket's own. */
static void slept(const char *what, int fd, size_t len, int flags, pid_t child, long start,
                  long time) {
    static char into[4096];
    long r = flags < 0 ? result(read(fd, into, len)) : result(recv(fd, into, len, flags));
    long took = now_ms() - start;
    printf("%s: %ld%s%s\n", what, r, took >= 300 ? ", after both" : "",
           took >= time ? ", to its time" : "");
    waitpid(child, NULL, 0);
}
static void waits(int family) {
    int end[2];
    pair(family, end);
    set(end[0], SO_RCVLOWAT, 100);
    printf("waits, family %d\n", family);
    /* A read that asks for fewer sleeps until the mark's bytes come. */
    patience(end[0], 5000);
    long start = now_ms();
    slept("read of 40 as 50 and 60 come", end[0], 40, 0, later(end[1], 50, 60), start, 5000);
    timed("the rest", end[0], 4096, MSG_DONTWAIT);
    start = now_ms();
    slept("read of 200 as 50 and 50 come", end[0], 200, 0, later(end[1], 50, 50), start, 5000);
    start = now_ms();
    slept("read() of 200 as 50 and 60 come", end[0], 200, -1, later(end[1], 50, 60), start, 5000);
    /* Fewer come: to its time. */
    patience(end[0], 700);
    start = now_ms();
    slept("read of 40 as 50 come", end[0], 40, 0, later(end[1], 50, 0), start, 700);
    timed("the rest", end[0], 4096, MSG_DONTWAIT);
    /* Some are there, and the rest of the mark comes. */
    send(end[1], bytes, 90, 0);
    start = now_ms();
    slept("read of 100 of 90 as 10 come", end[0], 100, 0, later(end[1], 10, 0), start, 700);
    timed("the rest", end[0], 4096, MSG_DONTWAIT);
    /* The end of the input. */
    patience(end[0], 5000);
    start = now_ms();
    slept("read of 200 as 30 and the end come", end[0], 200, 0, later(end[1], 30, -2), start,
          5000);
    timed("the rest", end[0], 4096, MSG_DONTWAIT);
    both(end);

    /* An urgent byte. */
    pair(family, end);
    set(end[0], SO_RCVLOWAT, 100);
    patience(end[0], 5000);
    start = now_ms();
    slept("read of 200 as 2 and an urgent byte come", end[0], 200, 0, later(end[1], 2, -1),
          start, 5000);
    timed("the rest", end[0], 4096, MSG_DONTWAIT);
    both(end);

    /* A reset behind fewer bytes: they are read, and the next read fails. */
    pair(family, end);
    set(end[0], SO_RCVLOWAT, 100);
    patience(end[0], 700);
    send(end[1], bytes, 50, 0);
    struct linger none = {1, 0};
    setsockopt(end[1], SOL_SOCKET, SO_LINGER, &none, sizeof none);
    close(end[1]);
    printf("reset behind 50: poll %#x\n", ready(end[0]) & (POLLIN | POLLERR));
    timed("read of 200", end[0], 200, 0);
    timed("the next", end[0], 200, 0);
    timed("and the next", end[0], 200, 0);
    close(end[0]);
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "inet-lowat")) return 99;
    static const int families[] = {AF_INET, AF_INET6};
    memset(bytes, 'z', sizeof bytes);
    long r = result(unshare(CLONE_NEWNET));
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq ifr = {.ifr_name = "lo", .ifr_flags = IFF_UP};
    printf("unshare %ld lo %ld\n", r, result(ioctl(s, SIOCSIFFLAGS, &ifr)));
    close(s);
    for (int i = 0; i < 2; i++) {
        values(families[i]);
        low_water(families[i]);
        waits(families[i]);
    }
    printf("the end, at %ld ms of the clock\n", now_ms());
    return 0;
}
