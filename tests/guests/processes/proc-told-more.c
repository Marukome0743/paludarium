/* What watches of a file the kernel makes are told where the plain table does
   not look: terminals, message queues, files that something keeps open or
   mapped, a proc file system mounted again, and fanotify's other marks. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fanotify.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int on_it, on_directory;
static void heard(int from) {
    char events[4096] __attribute__((aligned(8)));
    ssize_t n = from < 0 ? 0 : read(from, events, sizeof events);
    if (n <= 0) printf(" -");
    for (char *at = events; n > 0 && at < events + n;) {
        struct inotify_event *e = (struct inotify_event *)at;
        printf(" %#x%s%s", e->mask, e->len ? "=" : "", e->len ? e->name : "");
        at += sizeof *e + e->len;
    }
}
static void told(const char *what, long r) {
    printf("  %s %d:", what, r < 0 ? -errno : 0);
    heard(on_it), printf(" |"), heard(on_directory), puts("");
}
static int watched(const char *path) {
    int fd = inotify_init1(IN_NONBLOCK);
    if (inotify_add_watch(fd, path, IN_ALL_EVENTS) < 0) printf("  no watch of %s: %d\n", path, errno);
    return fd;
}
static void watch(const char *title, const char *path) {
    char directory[128];
    strcpy(directory, path);
    char *last = strrchr(directory, '/');
    last[last == directory] = 0;
    printf("%s\n", title);
    on_it = watched(path), on_directory = watched(directory);
}
static void unwatch(void) { close(on_it), close(on_directory); }
static void plain(const char *title, const char *path, int flags) {
    char b[8];
    watch(title, path);
    int fd = open(path, flags | O_NONBLOCK | O_NOCTTY);
    told("open", fd);
    long r = read(fd, b, 8);
    told("read", r);
    if (flags & O_RDWR) r = write(fd, "x", 1), told("write", r);
    r = close(fd), told("close", r);
    unwatch();
}
static void kept(const char *path) {
    char b[8];
    int before = open(path, O_RDONLY);
    watch(path, path);
    long r = read(before, b, 8);
    told("read of one open before the watch", r);
    int fd = open(path, O_RDONLY);
    told("open while it is open", fd);
    r = read(fd, b, 8), told("read", r);
    r = close(fd), told("close", r);
    r = close(before), told("close of the one before", r);
    fd = open(path, O_RDONLY), told("open once none is", fd);
    r = close(fd), told("close", r);
    int a = inotify_add_watch(on_it, path, IN_ALL_EVENTS);
    printf("  a second watch %d\n", a);
    fd = open(path, O_RDONLY), told("open then", fd);
    r = close(fd), told("close", r);
    unwatch();
}
static void fan(const char *title, const char *path, unsigned init, unsigned flags, uint64_t mask, const char *marked) {
    int fan = fanotify_init(init | FAN_NONBLOCK, O_RDONLY);
    int r = fanotify_mark(fan, FAN_MARK_ADD | flags, mask, AT_FDCWD, marked);
    printf("%s of %s for %s: %d\n", title, marked, path, r < 0 ? -errno : 0);
    char b[8];
    for (int step = 0; step < 3; step++) {
        static int fd;
        if (step == 0) fd = open(path, O_RDONLY);
        if (step == 1 && read(fd, b, 8) < 0) printf(" (%d)", errno);
        if (step == 2) close(fd);
        char events[4096] __attribute__((aligned(8)));
        ssize_t n = read(fan, events, sizeof events);
        printf("  %s:", step == 0 ? "open" : step == 1 ? "read" : "close");
        if (n < 0) printf(" %d", -errno);
        struct fanotify_event_metadata *e = (void *)events;
        for (; n > 0 && FAN_EVENT_OK(e, n); e = FAN_EVENT_NEXT(e, n)) {
            printf(" %#llx", (unsigned long long)e->mask);
            if (e->fd >= 0) {
                char link[64], to[128] = "";
                struct stat s;
                sprintf(link, "/proc/self/fd/%d", e->fd);
                readlink(link, to, sizeof to - 1);
                char *number = strstr(to, "/proc/");
                if (number && number[6] >= '0' && number[6] <= '9') strcpy(to, "of a process");
                printf("=%s flags %#x read %d", to, fcntl(e->fd, F_GETFL), read(e->fd, b, 8) < 0 ? -errno : 0);
                close(e->fd);
            }
            for (char *at = (char *)(e + 1); at < (char *)e + e->event_len;) {
                struct fanotify_event_info_header *h = (void *)at;
                struct fanotify_event_info_fid *f = (void *)at;
                struct file_handle *handle = (void *)f->handle;
                printf(" info %d", h->info_type);
                if (h->info_type == FAN_EVENT_INFO_TYPE_DFID_NAME) {
                    char *name = (char *)handle->f_handle + handle->handle_bytes;
                    printf("=%s", *name >= '0' && *name <= '9' ? "a number" : name);
                }
                at += h->len;
            }
        }
        puts("");
    }
    close(fan);
}
int main(void) {
    char b[64], name[64];
    long r;
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    kept("/proc/self/net/unix");
    kept("/proc/self/stat");
    kept("/proc/loadavg");
    /* Terminals. */
    int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    grantpt(master), unlockpt(master);
    strcpy(name, ptsname(master));
    int hold = open(name, O_RDWR | O_NOCTTY | O_NONBLOCK);
    plain("a terminal", name, O_RDWR);
    watch("a terminal by TIOCGPTPEER", name);
    int peer = ioctl(master, TIOCGPTPEER, O_RDWR | O_NOCTTY);
    told("open", peer);
    r = close(peer), told("close", r);
    write(master, "abc\n", 4);
    r = read(hold, b, 8), told("read", r);
    r = write(hold, "x", 1), told("write", r);
    unwatch();
    fflush(stdout);
    if (fork() == 0) {
        setsid();
        ioctl(hold, TIOCSCTTY, 0);
        plain("the controlling terminal", "/dev/tty", O_RDWR);
        watch("its own name then", name);
        int fd = open("/dev/tty", O_RDWR);
        told("open of /dev/tty", fd);
        r = close(fd), told("close", r);
        unwatch();
        fflush(stdout);
        _exit(0);
    }
    wait(NULL);
    signal(SIGHUP, SIG_IGN);
    /* Message queues. */
    mkdir("/dev/mqueue", 0755);
    if (access("/dev/mqueue/.", F_OK) == 0 && mount("none", "/dev/mqueue", "mqueue", 0, NULL)) printf("mqueue %d\n", errno);
    mq_unlink("/told");
    watch("the directory of queues", "/dev/mqueue");
    int q = mq_open("/told", O_RDWR | O_CREAT | O_NONBLOCK, 0600, NULL);
    told("mq_open makes one", q);
    int root = open("/dev/mqueue", O_RDONLY | O_DIRECTORY);
    told("open of it", root);
    r = close(root), told("close", r);
    unwatch();
    watch("a queue", "/dev/mqueue/told");
    r = mq_send(q, "a", 1, 0), told("mq_send", r);
    int again = open("/dev/mqueue/told", O_RDONLY);
    told("open", again);
    r = read(again, b, 8), told("read", r);
    r = close(again), told("close", r);
    int twice = mq_open("/told", O_RDONLY);
    told("mq_open", twice);
    r = mq_close(twice), told("mq_close", r);
    r = mq_close(q), told("mq_close of the first", r);
    r = mq_unlink("/told"), told("mq_unlink", r);
    unwatch();
    /* What keeps a description. */
    watch("/dev/zero mapped", "/dev/zero");
    int zero = open("/dev/zero", O_RDWR);
    told("open", zero);
    void *own = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, zero, 0), *shared = mmap(NULL, 4096, PROT_READ, MAP_SHARED, zero, 0);
    told("maps", own == MAP_FAILED || shared == MAP_FAILED ? -1 : 0);
    r = close(zero), told("close", r);
    r = munmap(shared, 4096), told("munmap of the shared one", r);
    r = munmap(own, 4096), told("munmap of the private one", r);
    unwatch();
    watch("in flight", "/proc/loadavg");
    int pair[2], fd = open("/proc/loadavg", O_RDONLY);
    socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
    char control[CMSG_SPACE(sizeof fd)] = {0};
    struct iovec part = {b, 1};
    struct msghdr m = {.msg_iov = &part, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control};
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof fd);
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    r = sendmsg(pair[0], &m, 0), told("sent", r);
    r = close(fd), told("close", r);
    r = close(pair[1]), told("the socket's close", r);
    unwatch();
    /* A proc file system mounted again. */
    mkdir("/dev/shm/proc", 0755);
    r = mount("proc", "/dev/shm/proc", "proc", 0, NULL);
    printf("mount %d\n", r < 0 ? -errno : 0);
    plain("there", "/dev/shm/proc/self/stat", O_RDONLY);
    plain("there", "/dev/shm/proc/loadavg", O_RDONLY);
    watch("there, opened in the first", "/dev/shm/proc/loadavg");
    fd = open("/proc/loadavg", O_RDONLY), told("open", fd);
    r = close(fd), told("close", r);
    unwatch();
    umount("/dev/shm/proc"), rmdir("/dev/shm/proc");
    fd = open("/dev/shm/bound", O_CREAT | O_WRONLY, 0600), close(fd);
    r = mount("/proc/version", "/dev/shm/bound", NULL, MS_BIND, NULL);
    printf("bind %d\n", r < 0 ? -errno : 0);
    watch("bound", "/proc/version");
    fd = open("/dev/shm/bound", O_RDONLY), told("open by the bind", fd);
    r = close(fd), told("close", r);
    unwatch();
    umount("/dev/shm/bound"), unlink("/dev/shm/bound");
    /* fanotify. */
    static const char *const files[] = {"/proc/loadavg", "/proc/self/stat", "/proc/self/net/unix", "/dev/null", "/dev/zero"};
    uint64_t all = FAN_OPEN | FAN_ACCESS | FAN_CLOSE;
    for (int i = 0; i < 5; i++) {
        char directory[64];
        strcpy(directory, files[i]);
        *strrchr(directory, '/') = 0;
        fan("a mark", files[i], FAN_CLASS_NOTIF, 0, all, files[i]);
        fan("its directory's", files[i], FAN_CLASS_NOTIF, 0, all | FAN_EVENT_ON_CHILD, directory);
        fan("a mount's", files[i], FAN_CLASS_NOTIF, FAN_MARK_MOUNT, all, directory);
        fan("a file system's", files[i], FAN_CLASS_NOTIF, FAN_MARK_FILESYSTEM, all, directory);
        fan("by handles", files[i], FAN_REPORT_FID, 0, all, files[i]);
        fan("by names", files[i], FAN_REPORT_DFID_NAME, 0, all | FAN_EVENT_ON_CHILD, directory);
    }
    puts("end");
    return 0;
}
