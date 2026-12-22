/* Socket options of TCP's and UDP's sockets of both families: each read as a
   new socket has it, set to several values and in several lengths, and read
   back, as root and as a user with no capabilities; in a network namespace
   of its own (so as root). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

static const struct kind {
    const char *name;
    int family, type;
} kinds[] = {
    {"tcp4", AF_INET, SOCK_STREAM},
    {"udp4", AF_INET, SOCK_DGRAM},
    {"tcp6", AF_INET6, SOCK_STREAM},
    {"udp6", AF_INET6, SOCK_DGRAM},
};
static long result(long r) { return r < 0 ? -errno : r; }

/* What getsockopt gives in room for `room` bytes: its return, and if it is
   0 the length and the bytes, at most the first 16. */
static void show(int fd, int level, int name, socklen_t room) {
    unsigned char bytes[256];
    memset(bytes, 0xee, sizeof bytes);
    socklen_t size = room;
    long r = result(getsockopt(fd, level, name, bytes, &size));
    if (r) {
        printf("%ld", r);
        return;
    }
    printf("%u:", size);
    for (socklen_t i = 0; i < size && i < 16; i++) printf("%02x", bytes[i]);
}
/* One option of one kind of socket, on a line. */
static void option(const struct kind *kind, int level, int name) {
    static const int values[] = {0, 1, 2, 3, 5, 100, 1000, 65536, 1 << 30, -1, -2, 0};
    static const unsigned char one[16] = {1};
    int fd = socket(kind->family, kind->type, 0);
    printf("%s %d/%d new ", kind->name, level, name);
    show(fd, level, name, 64);
    printf(" |");
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
        printf(" %d=%ld>", values[i], result(setsockopt(fd, level, name, &values[i], 4)));
        show(fd, level, name, 64);
    }
    close(fd);
    fd = socket(kind->family, kind->type, 0);
    printf(" | lengths");
    static const socklen_t lengths[] = {0, 1, 2, 3, 5, 8, 16, (socklen_t)-1};
    for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
        printf(" %d=%ld>", (int)lengths[i], result(setsockopt(fd, level, name, one, lengths[i])));
        show(fd, level, name, 64);
    }
    printf(" | null 0=%ld", result(setsockopt(fd, level, name, NULL, 0)));
    printf(" 4=%ld", result(setsockopt(fd, level, name, NULL, 4)));
    printf(" | room");
    for (socklen_t room = 0; room < 6; room++) {
        printf(" ");
        show(fd, level, name, room);
    }
    printf("\n");
    close(fd);
}
static const int levels[][2] = {{SOL_SOCKET, 90}, {IPPROTO_IP, 55}, {IPPROTO_TCP, 50}, {IPPROTO_UDP, 106}, {IPPROTO_IPV6, 80}};
#define EVERY 381
/* What every option of a socket reads as: its return, its length and at most
   16 bytes. */
struct reading {
    int level, name;
    long r;
    socklen_t size;
    unsigned char bytes[16];
};
static void read_all(int fd, struct reading *all) {
    for (size_t l = 0; l < sizeof levels / sizeof *levels; l++)
        for (int name = 1; name <= levels[l][1]; name++, all++) {
            memset(all, 0, sizeof *all);
            all->level = levels[l][0];
            all->name = name;
            all->size = sizeof all->bytes;
            all->r = result(getsockopt(fd, all->level, name, all->bytes, &all->size));
            if (all->r) all->size = 0;
        }
}
/* Of the options that read otherwise in `now` than in `was`, each but the
   socket's cookie and TCP_INFO. */
static void changed(const struct reading *was, const struct reading *now) {
    for (int i = 0; i < EVERY; i++, was++, now++) {
        if ((now->level == SOL_SOCKET && now->name == 57) || (now->level == IPPROTO_TCP && now->name == 11)) continue;
        if (was->r == now->r && was->size == now->size && !memcmp(was->bytes, now->bytes, sizeof was->bytes)) continue;
        printf(" %d/%d=", now->level, now->name);
        if (now->r) printf("%ld", now->r);
        for (socklen_t b = 0; b < now->size && b < 16; b++) printf("%02x", now->bytes[b]);
    }
}
static const int tries[] = {1, 2, 1000, 65536};
static int set_first(int fd, int level, int name) {
    for (size_t v = 0; v < sizeof tries / sizeof *tries; v++)
        if (!setsockopt(fd, level, name, &tries[v], 4)) return tries[v];
    return 0;
}
/* Which options read otherwise once one is set. */
static void cross(void) {
    static struct reading was[EVERY], now[EVERY];
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        for (size_t l = 0; l < sizeof levels / sizeof *levels; l++)
            for (int name = 1; name <= levels[l][1]; name++) {
                int fd = socket(kinds[k].family, kinds[k].type, 0);
                read_all(fd, was);
                int value = set_first(fd, levels[l][0], name);
                if (value) {
                    read_all(fd, now);
                    printf("cross %s %d/%d=%d:", kinds[k].name, levels[l][0], name, value);
                    changed(was, now);
                    printf("\n");
                }
                close(fd);
            }
}
/* Which options a connection accepted has of its listener, each set alone,
   before it listens. */
static void inherited(void) {
    static struct reading was[EVERY], now[EVERY];
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++) {
        if (kinds[k].type != SOCK_STREAM) continue;
        for (int turn = 0, l = -1, name = 1; turn < EVERY + 1; turn++) {
            struct sockaddr_storage at;
            socklen_t size = sizeof at;
            memset(&at, 0, sizeof at);
            at.ss_family = kinds[k].family;
            int listener = socket(kinds[k].family, SOCK_STREAM, 0), value = 1;
            if (l >= 0) value = set_first(listener, levels[l][0], name);
            if (value && !bind(listener, (struct sockaddr *)&at, kinds[k].family == AF_INET ? 16 : 28) && !listen(listener, 1)) {
                getsockname(listener, (struct sockaddr *)&at, &size);
                if (kinds[k].family == AF_INET)
                    ((struct sockaddr_in *)&at)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                else
                    ((struct sockaddr_in6 *)&at)->sin6_addr = in6addr_loopback;
                int client = socket(kinds[k].family, SOCK_STREAM, 0);
                /* No connection comes where an option holds it back. */
                struct timeval limit = {0, 300000};
                setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
                long c = result(connect(client, (struct sockaddr *)&at, size));
                setsockopt(listener, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
                int fd = accept(listener, NULL, NULL);
                if (l >= 0) printf("accepted %s %d/%d=%d:", kinds[k].name, levels[l][0], name, value);
                else printf("accepted %s:", kinds[k].name);
                if (fd < 0) printf(" connect=%ld accept=%ld", c, result(fd));
                else if (l < 0) {
                    int plain = socket(kinds[k].family, SOCK_STREAM, 0);
                    read_all(plain, now);
                    read_all(fd, was);
                    changed(now, was);
                    close(plain);
                } else {
                    read_all(fd, now);
                    changed(was, now);
                }
                printf("\n");
                if (fd >= 0) close(fd);
                close(client);
            }
            close(listener);
            if (l < 0) l = 0;
            else if (++name > levels[l][1]) {
                name = 1;
                if (++l == sizeof levels / sizeof *levels) break;
            }
        }
    }
}
/* Where the values an option takes begin and end, and what it makes of
   them: a line's part for each value whose return changes or that reads as
   neither itself nor what the last did. */
static void bounds(void) {
    static const int names[][2] = {{0, 10}, {1, 18}, {1, 46}, {1, 70}, {1, 72}, {6, 2}, {6, 7}, {6, 8}, {6, 9}, {6, 10}, {6, 23}, {6, 27}, {6, 37}, {6, 44}, {6, 45}, {6, 46}, {17, 100}, {41, 23}, {41, 24}, {41, 72}};
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
            int fd = socket(kinds[k].family, kinds[k].type, 0), got = 0, last = 0, same = -1;
            long before = 1;
            printf("bounds %s %d/%d:", kinds[k].name, names[i][0], names[i][1]);
            for (long v = -3; v <= 0x7fffffffL;) {
                int value = (int)v;
                long r = result(setsockopt(fd, names[i][0], names[i][1], &value, 4));
                socklen_t size = 4;
                got = 0;
                getsockopt(fd, names[i][0], names[i][1], &got, &size);
                if (r != before || (!r && (got == value) != same) || (!r && got != value && got != last)) printf(" %d=%ld>%d", value, r, got);
                before = r;
                same = got == value;
                last = got;
                /* Every value to 2100, then those about each multiple of
                   500 to 310000, and about each power of two. */
                if (v < 2100) v++;
                else if (v < 310000) v += v % 500 == 499 || v % 500 == 0 ? 1 : 499 - v % 500;
                else {
                    long p = 1 << 18;
                    while (p + 1 <= v) p <<= 1;
                    v = v < p - 1 ? p - 1 : v + 1;
                }
            }
            printf("\n");
            close(fd);
        }
    /* IP_LOCAL_PORT_RANGE: the lowest port below, the highest above. */
    static const unsigned ranges[][2] = {{0, 0}, {1000, 0}, {0, 1000}, {1000, 1000}, {1000, 2000}, {2000, 1000}, {65535, 1}, {1, 65535}};
    for (size_t i = 0; i < sizeof ranges / sizeof *ranges; i++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        unsigned value = ranges[i][1] << 16 | ranges[i][0];
        printf("range %u-%u=%ld>", ranges[i][0], ranges[i][1], result(setsockopt(fd, IPPROTO_IP, 51, &value, 4)));
        show(fd, IPPROTO_IP, 51, 4);
        printf("\n");
        close(fd);
    }
}
/* The buffer limits' files, and what SO_SNDBUF and SO_RCVBUF give of sizes at
   and about them. */
static void file_is(const char *path) {
    char text[64] = "";
    int fd = open(path, O_RDONLY);
    long n = fd < 0 ? -errno : result(read(fd, text, sizeof text - 1));
    if (fd >= 0) close(fd);
    text[strcspn(text, "\n")] = 0;
    int w = open(path, O_WRONLY);
    printf("file %s: read=%ld '%s' write open=%ld\n", path, n, text, w < 0 ? -(long)errno : 0L);
    if (w >= 0) close(w);
}
static void buffer_rows(const char *where) {
    static const int sizes[] = {0, 2304, 106496, 212991, 212992, 212993, 425984, 4194303, 4194304, 4194305, 8388608, 1073741824, -1};
    static const struct {
        const char *name;
        int family, type;
    } all[] = {{"tcp4", AF_INET, SOCK_STREAM}, {"udp4", AF_INET, SOCK_DGRAM}, {"udp6", AF_INET6, SOCK_DGRAM}, {"unix", AF_UNIX, SOCK_STREAM}, {"unixdgram", AF_UNIX, SOCK_DGRAM}, {"netlink", 16, SOCK_RAW}, {"mctp", 45, SOCK_DGRAM}};
    printf("== %s\n", where);
    file_is("/proc/sys/net/core/wmem_max");
    file_is("/proc/sys/net/core/rmem_max");
    file_is("/proc/sys/net/core/wmem_default");
    file_is("/proc/sys/net/core/rmem_default");
    for (size_t k = 0; k < sizeof all / sizeof *all; k++)
        for (int name = SO_SNDBUF; name <= SO_RCVBUF; name++) {
            int fd = socket(all[k].family, all[k].type, 0), got = -1;
            socklen_t size = sizeof got;
            if (fd < 0) {
                printf("%s: %d\n", all[k].name, -errno);
                break;
            }
            getsockopt(fd, SOL_SOCKET, name, &got, &size);
            printf("%s %s: new=%d", all[k].name, name == SO_SNDBUF ? "SO_SNDBUF" : "SO_RCVBUF", got);
            for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
                long r = result(setsockopt(fd, SOL_SOCKET, name, &sizes[i], sizeof sizes[i]));
                getsockopt(fd, SOL_SOCKET, name, &got, &size);
                printf(" %d=%ld>%d", sizes[i], r, got);
            }
            printf("\n");
            close(fd);
        }
}
static void write_file(const char *path, const char *value) {
    int fd = open(path, O_WRONLY);
    printf("write %s %s: %ld\n", path, value, fd < 0 ? -(long)errno : result(write(fd, value, strlen(value))));
    if (fd >= 0) close(fd);
}
static int buffers(void) {
    int first = open("/proc/self/ns/net", O_RDONLY);
    buffer_rows("first namespace");
    printf("unshare=%ld\n", result(unshare(CLONE_NEWNET)));
    buffer_rows("new namespace");
    int new = open("/proc/self/ns/net", O_RDONLY);
    /* Whether the first namespace's limit is the new one's. */
    printf("setns=%ld\n", result(setns(first, CLONE_NEWNET)));
    write_file("/proc/sys/net/core/wmem_max", "300000");
    write_file("/proc/sys/net/core/rmem_max", "310000");
    printf("setns=%ld\n", result(setns(new, CLONE_NEWNET)));
    buffer_rows("new namespace, the first's limits 300000 and 310000");
    printf("setns=%ld\n", result(setns(first, CLONE_NEWNET)));
    write_file("/proc/sys/net/core/wmem_max", "4194304");
    write_file("/proc/sys/net/core/rmem_max", "4194304");
    return 0;
}
static int sweep(void) {
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        for (size_t l = 0; l < sizeof levels / sizeof *levels; l++)
            for (int name = 1; name <= levels[l][1]; name++) option(&kinds[k], levels[l][0], name);
    return 0;
}
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "buffers")) return buffers();
    printf("unshare=%ld\n", result(unshare(CLONE_NEWNET)));
    fflush(stdout);
    int status = 2;
    if (!strcmp(argv[1], "more")) {
        int control = socket(AF_INET, SOCK_DGRAM, 0);
        struct ifreq lo = {.ifr_name = "lo"};
        lo.ifr_flags = IFF_UP | IFF_RUNNING;
        printf("lo up=%ld\n", result(ioctl(control, SIOCSIFFLAGS, &lo)));
        close(control);
        cross();
        bounds();
        inherited();
        status = 0;
    }
    if (!strcmp(argv[1], "sweep")) {
        printf("root\n");
        status = sweep();
        fflush(stdout);
        pid_t child = fork();
        if (child == 0) {
            printf("setresuid=%ld\n", result(setresuid(65534, 65534, 65534)));
            sweep();
            fflush(stdout);
            _exit(0);
        }
        waitpid(child, NULL, 0);
    }
    return status;
}
