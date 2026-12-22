/* Socket options of TCP's and UDP's sockets of both families: each read as a
   new socket has it, set to several values and in several lengths, and read
   back, as root and as a user with no capabilities; in a network namespace
   of its own (so as root). */
#define _GNU_SOURCE
#include <errno.h>
#include <netinet/in.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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
static int sweep(void) {
    static const int levels[][2] = {{SOL_SOCKET, 90}, {IPPROTO_IP, 55}, {IPPROTO_TCP, 50}, {IPPROTO_UDP, 106}, {IPPROTO_IPV6, 80}};
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++)
        for (size_t l = 0; l < sizeof levels / sizeof *levels; l++)
            for (int name = 1; name <= levels[l][1]; name++) option(&kinds[k], levels[l][0], name);
    return 0;
}
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    printf("unshare=%ld\n", result(unshare(CLONE_NEWNET)));
    fflush(stdout);
    int status = 2;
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
