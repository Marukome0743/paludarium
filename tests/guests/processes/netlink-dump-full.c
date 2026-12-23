/* A netlink dump asked for while the reservations of mq_notify's SIGEV_THREAD
   cookies fill the socket's receive buffer, with nothing queued: what the
   socket gives then, as each reservation goes, which leaves a cookie to
   read, to a second dump asked for meanwhile, and to later dumps.
   In a network namespace of its own (so as root). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#define COUNT 8

static long result(long r) { return r < 0 ? -errno : r; }
static int fd;
/* RTM_GETLINK (18) with NLM_F_REQUEST and NLM_F_DUMP. */
static void ask(const char *label) {
    struct {
        unsigned length;
        unsigned short type, flags;
        unsigned sequence, port;
        unsigned char family[16];
    } message = {.length = sizeof message, .type = 18, .flags = 0x301, .sequence = 1};
    printf("%s: %ld\n", label, result(send(fd, &message, sizeof message, 0)));
}
/* What the socket gives until it has nothing: each message's type, a run of
   one type once, with an error's or an end's number. */
static void given(const char *label) {
    static _Alignas(8) unsigned char buffer[65536];
    int last = -1;
    printf("%s:", label);
    for (int tries = 0; tries < 200; tries++) {
        long n = result(recv(fd, buffer, sizeof buffer, MSG_DONTWAIT));
        if (n < 0) {
            printf(" recv=%ld", n);
            if (n == -EAGAIN) break;
            last = -1;
            continue;
        }
        /* A cookie is of nothing but zeros and its last byte. */
        if (n == 32 && !buffer[0]) {
            printf(" cookie");
            last = -1;
            continue;
        }
        for (long at = 0; at + 16 <= n;) {
            unsigned length;
            unsigned short type;
            int number;
            memcpy(&length, buffer + at, 4);
            memcpy(&type, buffer + at + 4, 2);
            memcpy(&number, buffer + at + 16, 4);
            if (length < 16) break;
            if (type == 2 || type == 3)
                printf(" %s=%d", type == 2 ? "error" : "done", number);
            else if (type != last)
                printf(" type %d", type);
            last = type;
            at += (length + 3) & ~3u;
        }
    }
    printf("\n");
}
int main(void) {
    static char cookie[32];
    int queues[COUNT];
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("unshare=%ld\n", result(unshare(CLONE_NEWNET)));
    fd = socket(AF_NETLINK, SOCK_RAW, 0);
    struct {
        void *value;
        int signal, notify;
        char rest[48];
    } event = {cookie, fd, 2 /* SIGEV_THREAD */, {0}};
    for (int i = 0; i < COUNT; i++) {
        char name[32];
        snprintf(name, sizeof name, "netlink-dump-full-%d", i);
        syscall(SYS_mq_unlink, name);
        queues[i] = (int)syscall(SYS_mq_open, name, O_RDWR | O_CREAT | O_EXCL, 0600, NULL);
        syscall(SYS_mq_unlink, name);
        printf("mq_notify=%ld\n", queues[i] < 0 ? (long)queues[i] : result(syscall(SYS_mq_notify, queues[i], &event)));
    }
    /* The least there is, which they fill. */
    int one = 1;
    printf("SO_RCVBUF=%ld\n", result(setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &one, sizeof one)));
    ask("full");
    given("full");
    for (int i = 0; i < COUNT; i++) {
        char label[32];
        close(queues[i]);
        if (i == COUNT - 3) ask("second");
        snprintf(label, sizeof label, "closed %d", i + 1);
        given(label);
    }
    ask("third");
    given("third");
    return 0;
}
