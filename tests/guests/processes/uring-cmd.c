/* IORING_OP_URING_CMD and _URING_CMD128 on sockets: the checks as the
 * command is prepared; a file with no commands; SOCKET_URING_OP_SIOCINQ and
 * _SIOCOUTQ of UDP, TCP, AF_UNIX and netlink sockets; _GETSOCKOPT, which
 * gives the length, and _SETSOCKOPT; and _GETSOCKNAME. It runs in a network
 * namespace of its own, with `lo` up. Nothing printed depends on a port or
 * a system's settings. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

/* <linux/io_uring.h>, which musl has not. */
struct io_uring_params {
    uint32_t sq_entries, cq_entries, flags, sq_thread_cpu, sq_thread_idle, features, wq_fd,
        resv[3];
    struct {
        uint32_t head, tail, ring_mask, ring_entries, flags, dropped, array, resv1;
        uint64_t user_addr;
    } sq_off;
    struct {
        uint32_t head, tail, ring_mask, ring_entries, overflow, cqes, flags, resv1;
        uint64_t user_addr;
    } cq_off;
};
/* The entry as a command takes it. */
struct sqe {
    uint8_t opcode, flags;
    uint16_t ioprio;
    int32_t fd;
    uint32_t cmd_op, pad1;
    uint32_t level, optname; /* addr */
    uint32_t len, cmd_flags;
    uint64_t user_data;
    uint16_t buf_index, personality;
    uint32_t optlen;
    uint64_t optval; /* addr3 */
    uint64_t pad2;
};
struct cqe {
    uint64_t user_data;
    int32_t res;
    uint32_t flags;
};
#define NETLINK_ROUTE 0 /* <linux/netlink.h> */
#define IOSQE_FIXED_FILE (1 << 0)
#define IOSQE_BUFFER_SELECT (1 << 5)
#define IORING_SETUP_SQE128 (1 << 10)
#define IORING_OP_URING_CMD 46
#define IORING_OP_URING_CMD128 64
#define IORING_URING_CMD_FIXED (1 << 0)
#define IORING_URING_CMD_MULTISHOT (1 << 1)
#define IORING_ENTER_GETEVENTS 1
#define IORING_REGISTER_FILES 2
enum {
    SIOCINQ_OP,
    SIOCOUTQ_OP,
    GETSOCKOPT_OP,
    SETSOCKOPT_OP,
    TX_TIMESTAMP_OP,
    GETSOCKNAME_OP,
};

struct ring {
    int fd;
    size_t stride;
    char *sq;
    char *sqes;
    struct io_uring_params p;
};

static uint32_t *at(struct ring *r, uint32_t off) { return (uint32_t *)(r->sq + off); }

static int setup(struct ring *r, uint32_t flags) {
    memset(&r->p, 0, sizeof r->p);
    r->p.flags = flags;
    r->stride = flags & IORING_SETUP_SQE128 ? 128 : 64;
    r->fd = (int)syscall(SYS_io_uring_setup, 4L, &r->p);
    if (r->fd < 0) return -1;
    size_t sq_len = r->p.sq_off.array + r->p.sq_entries * 4;
    size_t cq_len = r->p.cq_off.cqes + r->p.cq_entries * sizeof(struct cqe);
    r->sq = mmap(NULL, sq_len > cq_len ? sq_len : cq_len, PROT_READ | PROT_WRITE, MAP_SHARED, r->fd,
                 0);
    r->sqes = mmap(NULL, r->p.sq_entries * r->stride, PROT_READ | PROT_WRITE, MAP_SHARED, r->fd,
                   0x10000000);
    return r->sq == MAP_FAILED || r->sqes == MAP_FAILED ? -1 : 0;
}

/* Submits `e` alone and gives its result. */
static int submit(struct ring *r, const struct sqe *e) {
    uint32_t tail = *at(r, r->p.sq_off.tail);
    uint32_t slot = tail & *at(r, r->p.sq_off.ring_mask);
    memset(r->sqes + slot * r->stride, 0, r->stride);
    memcpy(r->sqes + slot * r->stride, e, sizeof *e);
    at(r, r->p.sq_off.array)[slot] = slot;
    __atomic_store_n(at(r, r->p.sq_off.tail), tail + 1, __ATOMIC_RELEASE);
    long n = syscall(SYS_io_uring_enter, r->fd, 1L, 1L, (long)IORING_ENTER_GETEVENTS, NULL, 0L);
    if (n != 1) return 1000 + (n < 0 ? errno : 0);
    uint32_t head = *at(r, r->p.cq_off.head);
    struct cqe *cqes = (struct cqe *)(r->sq + r->p.cq_off.cqes);
    int res = cqes[head & *at(r, r->p.cq_off.ring_mask)].res;
    __atomic_store_n(at(r, r->p.cq_off.head), head + 1, __ATOMIC_RELEASE);
    return res;
}

static struct sqe cmd(int fd, uint32_t op) {
    struct sqe e = {.opcode = IORING_OP_URING_CMD, .fd = fd, .cmd_op = op, .user_data = 1};
    return e;
}

static struct sqe option(int fd, uint32_t op, int level, int name, void *value, uint32_t len) {
    struct sqe e = cmd(fd, op);
    e.level = (uint32_t)level;
    e.optname = (uint32_t)name;
    e.optval = (uintptr_t)value;
    e.optlen = len;
    return e;
}

static struct sqe name(int fd, void *address, socklen_t *len, uint32_t peer) {
    struct sqe e = cmd(fd, GETSOCKNAME_OP);
    uintptr_t where = (uintptr_t)address;
    e.level = (uint32_t)where;
    e.optname = (uint32_t)(where >> 32);
    e.optval = (uintptr_t)len;
    e.optlen = peer;
    return e;
}

static struct ring r;

static void show(const char *label, struct sqe e) { printf("%s %d\n", label, submit(&r, &e)); }

/* The checks as the entry is prepared, and the files with no commands. */
static void prepared(int unix_socket) {
    struct sqe e = cmd(unix_socket, SIOCINQ_OP);
    e.pad1 = 1;
    show("pad1", e);
    e = cmd(unix_socket, SIOCINQ_OP);
    e.cmd_flags = 4;
    show("unknown-flag", e);
    e.cmd_flags = IORING_URING_CMD_FIXED | IORING_URING_CMD_MULTISHOT;
    e.flags = IOSQE_BUFFER_SELECT;
    show("fixed-multishot", e);
    e.cmd_flags = IORING_URING_CMD_MULTISHOT;
    e.flags = 0;
    show("multishot-alone", e);
    e.cmd_flags = 0;
    e.flags = IOSQE_BUFFER_SELECT;
    show("select-alone", e);
    show("no-descriptor", cmd(900, SIOCINQ_OP));
    int pipes[2];
    if (pipe(pipes)) return;
    show("pipe", cmd(pipes[0], GETSOCKOPT_OP));
    e = cmd(pipes[0], SIOCINQ_OP);
    e.cmd_flags = IORING_URING_CMD_MULTISHOT;
    e.flags = IOSQE_BUFFER_SELECT;
    show("pipe-multishot", e);
    show("unknown-op", cmd(unix_socket, 999));
    e = cmd(unix_socket, SIOCINQ_OP);
    e.ioprio = 1;
    show("ioprio", e);
    show("unix-siocinq", cmd(unix_socket, SIOCINQ_OP));
    show("unix-siocoutq", cmd(unix_socket, SIOCOUTQ_OP));
    show("tx-timestamp-cqe16", cmd(unix_socket, TX_TIMESTAMP_OP));
}

/* _GETSOCKOPT and _SETSOCKOPT on an AF_UNIX socket. */
static void options(int s) {
    unsigned char value[8];
    const struct {
        const char *label;
        int level, name;
        uint32_t len;
    } gets[] = {
        {"type", SOL_SOCKET, SO_TYPE, 4},    {"type-short", SOL_SOCKET, SO_TYPE, 2},
        {"type-long", SOL_SOCKET, SO_TYPE, 8}, {"type-negative", SOL_SOCKET, SO_TYPE, (uint32_t)-1},
        {"unknown", SOL_SOCKET, 9999, 4},    {"tcp-level", IPPROTO_TCP, 1, 4},
    };
    for (unsigned i = 0; i < sizeof gets / sizeof *gets; i++) {
        memset(value, 0xee, sizeof value);
        struct sqe e = option(s, GETSOCKOPT_OP, gets[i].level, gets[i].name, value, gets[i].len);
        int res = submit(&r, &e);
        printf("get-%s %d %02x %02x %02x %02x %02x\n", gets[i].label, res, value[0], value[1],
               value[2], value[3], value[4]);
    }
    show("get-fault", option(s, GETSOCKOPT_OP, SOL_SOCKET, SO_TYPE, (void *)8, 4));
    int on = 1;
    show("set-passcred", option(s, SETSOCKOPT_OP, SOL_SOCKET, SO_PASSCRED, &on, 4));
    show("set-short", option(s, SETSOCKOPT_OP, SOL_SOCKET, SO_PASSCRED, &on, 2));
    show("set-fault", option(s, SETSOCKOPT_OP, SOL_SOCKET, SO_PASSCRED, (void *)8, 4));
    int got = -1;
    socklen_t len = sizeof got;
    getsockopt(s, SOL_SOCKET, SO_PASSCRED, &got, &len);
    printf("passcred %d\n", got);
}

/* _GETSOCKNAME of `s`: the length and family, or the error. */
static void named(const char *label, int s, uint32_t peer) {
    struct sockaddr_storage address;
    memset(&address, 0, sizeof address);
    socklen_t len = sizeof address;
    struct sqe e = name(s, &address, &len, peer);
    int res = submit(&r, &e);
    printf("%s %d len=%u family=%u\n", label, res, len, address.ss_family);
}

static void names(int unix_socket) {
    named("name-unix", unix_socket, 0);
    named("peer-unix", unix_socket, 1);
    struct sockaddr_storage address;
    socklen_t len = sizeof address;
    struct sqe e = name(unix_socket, &address, &len, 2);
    show("name-peer2", e);
    e = name(unix_socket, &address, &len, 0);
    e.ioprio = 1;
    show("name-ioprio", e);
    e = name(unix_socket, &address, &len, 0);
    e.len = 1;
    show("name-len", e);
    e = name(unix_socket, &address, &len, 0);
    e.cmd_flags = IORING_URING_CMD_FIXED;
    show("name-fixed", e);
    show("name-no-length", name(unix_socket, &address, NULL, 0));
}

/* What `fd`'s queues hold, as commands. */
static void queues(const char *label, int fd) {
    int in = submit(&r, &(struct sqe){.opcode = IORING_OP_URING_CMD, .fd = fd, .user_data = 1});
    int out = submit(&r, &(struct sqe){.opcode = IORING_OP_URING_CMD, .fd = fd,
                                       .cmd_op = SIOCOUTQ_OP, .user_data = 1});
    printf("%s in=%d out=%d\n", label, in, out);
}

static int inet(void) {
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof to;
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    if (bind(a, (struct sockaddr *)&to, sizeof to) || getsockname(a, (struct sockaddr *)&to, &len))
        return 83;
    queues("udp-empty", a);
    if (sendto(b, "four", 4, 0, (struct sockaddr *)&to, sizeof to) != 4) return 84;
    if (sendto(b, "sixsix", 6, 0, (struct sockaddr *)&to, sizeof to) != 6) return 84;
    struct pollfd p = {.fd = a, .events = POLLIN};
    poll(&p, 1, 5000);
    queues("udp-two", a);
    queues("udp-sender", b);
    int type = 0;
    show("udp-type", option(a, GETSOCKOPT_OP, SOL_SOCKET, SO_TYPE, &type, 4));
    printf("udp-type-value %d\n", type);
    named("udp-name", a, 0);
    named("udp-peer", a, 1);
    struct sockaddr_in got;
    socklen_t got_len = sizeof got;
    struct sqe e = name(a, &got, &got_len, 0);
    submit(&r, &e);
    printf("udp-name-matches %d\n", got_len == len && !memcmp(&got, &to, sizeof got));
    /* TCP: a socket not connected, a listener, and a connection. */
    int fresh = socket(AF_INET, SOCK_STREAM, 0);
    queues("tcp-fresh", fresh);
    int listener = socket(AF_INET, SOCK_STREAM, 0), client = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in where = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    len = sizeof where;
    if (bind(listener, (struct sockaddr *)&where, sizeof where) || listen(listener, 1) ||
        getsockname(listener, (struct sockaddr *)&where, &len) ||
        connect(client, (struct sockaddr *)&where, sizeof where))
        return 85;
    queues("tcp-listener", listener);
    int server = accept(listener, NULL, NULL);
    if (server < 0) return 86;
    if (send(client, "hello", 5, 0) != 5) return 87;
    p.fd = server;
    poll(&p, 1, 5000);
    int in = submit(&r, &(struct sqe){.opcode = IORING_OP_URING_CMD, .fd = server, .user_data = 1});
    printf("tcp-server in=%d\n", in);
    char buf[8];
    if (recv(server, buf, sizeof buf, 0) != 5) return 88;
    queues("tcp-read", server);
    named("tcp-peer", client, 1);
    int nl = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    queues("netlink", nl);
    named("netlink-name", nl, 0);
    /* A registered descriptor, and a 128-byte command. */
    int files[1] = {a};
    if (syscall(SYS_io_uring_register, r.fd, IORING_REGISTER_FILES, files, 1L)) return 89;
    e = cmd(0, SIOCINQ_OP);
    e.flags = IOSQE_FIXED_FILE;
    show("fixed-siocinq", e);
    e = cmd(a, SIOCINQ_OP);
    e.opcode = IORING_OP_URING_CMD128;
    show("cmd128-sqe64", e);
    struct ring wide = r;
    if (setup(&r, IORING_SETUP_SQE128)) return 90;
    show("cmd128", e);
    e.opcode = IORING_OP_URING_CMD;
    show("cmd-sqe128", e);
    r = wide;
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "uring-cmd")) return 99;
    alarm(20);
    if (unshare(CLONE_NEWNET)) return 80;
    struct ifreq ifr = {0};
    strcpy(ifr.ifr_name, "lo");
    int up = socket(AF_INET, SOCK_DGRAM, 0);
    if (ioctl(up, SIOCGIFFLAGS, &ifr)) return 81;
    ifr.ifr_flags |= IFF_UP;
    if (ioctl(up, SIOCSIFFLAGS, &ifr)) return 81;
    if (setup(&r, 0)) return 82;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) return 82;
    prepared(pair[0]);
    options(pair[0]);
    names(pair[0]);
    return inet();
}
