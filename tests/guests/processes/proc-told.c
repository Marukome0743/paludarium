/* What a watch of a file the kernel makes (in /proc and /dev) is told: by the
   file, how it was opened, what is done with it, and who watches: inotify on
   it or on its directory, and fanotify on it. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fanotify.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

static int on_it, on_directory, by_fanotify;
static void inotify_told(int from) {
    char events[4096] __attribute__((aligned(8)));
    ssize_t n = from < 0 ? 0 : read(from, events, sizeof events);
    if (n <= 0) printf(" -");
    for (char *at = events; n > 0 && at < events + n;) {
        struct inotify_event *e = (struct inotify_event *)at;
        printf(" %#x%s%s", e->mask, e->len ? "=" : "", e->len ? e->name : "");
        at += sizeof *e + e->len;
    }
}
static void fanotify_told(void) {
    struct fanotify_event_metadata events[64], *e = events;
    ssize_t n = by_fanotify < 0 ? 0 : read(by_fanotify, events, sizeof events);
    if (n <= 0) printf(" -");
    for (; n > 0 && FAN_EVENT_OK(e, n); e = FAN_EVENT_NEXT(e, n)) {
        printf(" %#llx", (unsigned long long)e->mask);
        if (e->fd >= 0) close(e->fd);
    }
}
static void told(const char *what) {
    printf("  %s:", what);
    inotify_told(on_it);
    printf(" |");
    inotify_told(on_directory);
    printf(" |");
    fanotify_told();
    puts("");
}
static void watch(const char *path) {
    char directory[128];
    strcpy(directory, path);
    char *last = strrchr(directory, '/');
    last[last == directory] = 0;
    on_it = inotify_init1(IN_NONBLOCK), on_directory = inotify_init1(IN_NONBLOCK);
    int a = inotify_add_watch(on_it, path, IN_ALL_EVENTS), ea = errno;
    int b = inotify_add_watch(on_directory, directory, IN_ALL_EVENTS), eb = errno;
    by_fanotify = fanotify_init(FAN_CLASS_NOTIF | FAN_NONBLOCK, O_RDONLY);
    int ec = errno, c = by_fanotify;
    if (c >= 0)
        c = fanotify_mark(by_fanotify, FAN_MARK_ADD, FAN_OPEN | FAN_ACCESS | FAN_MODIFY | FAN_CLOSE | FAN_ONDIR, AT_FDCWD, path), ec = errno;
    printf("%s: watches %d %d %d\n", path, a < 0 ? -ea : 0, b < 0 ? -eb : 0, c < 0 ? -ec : 0);
}
static void unwatch(void) { close(on_it), close(on_directory), close(by_fanotify); }
static void result(const char *what, long r) {
    printf("  %s %s%d", what, r > 0 ? "some " : "", r < 0 ? -errno : 0);
}
static void looked(const char *path, int flags) {
    char b[64];
    struct stat s;
    int fd = open(path, flags | O_NONBLOCK);
    printf(" open %#o %d", flags, fd < 0 ? -errno : 0);
    told("");
    if (fd < 0) return;
    if (!(flags & O_WRONLY)) {
        ssize_t got = read(fd, b, 8);
        result("read", got), told("");
        result("pread", pread(fd, b, 8, 0)), told("");
    }
    result("fstat", fstat(fd, &s)), told("");
    int two = dup(fd);
    close(two), told("a dup closed");
    close(fd), told("closed");
}
/* What else is done with a file of `path`, which `writes` for one that takes
   what is written. */
static void done(const char *path, const char *writes) {
    char b[64], link[64];
    struct stat s;
    int fd = open(path, (writes ? O_RDWR : O_RDONLY) | O_NONBLOCK), out = open("/dev/shm/told", O_RDWR | O_CREAT | O_TRUNC, 0600), pipes[2];
    pipe(pipes);
    result("open", fd), told("");
    struct iovec part = {b, 4};
    result("readv", readv(fd, &part, 1)), told("");
    result("sendfile", sendfile(out, fd, NULL, 4)), told("");
    result("splice", splice(fd, NULL, pipes[1], NULL, 4, 0)), told("");
    result("read of 0", read(fd, b, 0)), told("");
    result("read to nowhere", read(fd, NULL, 4)), told("");
    void *at = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    result("mmap", at == MAP_FAILED ? -1 : 0), told("");
    if (at != MAP_FAILED) munmap(at, 4096);
    result("lseek", lseek(fd, 0, SEEK_SET) < 0 ? -1 : 0), told("");
    if (writes) {
        result("write", write(fd, writes, strlen(writes))), told("");
        result("pwrite", pwrite(fd, writes, strlen(writes), 0)), told("");
        struct iovec from = {(void *)writes, strlen(writes)};
        result("writev", writev(fd, &from, 1)), told("");
        result("write of 0", write(fd, writes, 0)), told("");
        result("ftruncate", ftruncate(fd, 0)), told("");
    }
    sprintf(link, "/proc/self/fd/%d", fd);
    int again = open(link, O_RDONLY);
    result("open by its link", again), told("");
    close(again), told("that closed");
    int pid = fork();
    if (pid == 0) {
        close(fd);
        _exit(0);
    }
    waitpid(pid, NULL, 0), told("a child's closed");
    if ((pid = fork()) == 0) {
        for (int i = 0; i < 50; i++) usleep(1000);
        _exit(0);
    }
    close(fd), told("closed, a child has it");
    waitpid(pid, NULL, 0), told("that ended");
    result("stat", stat(path, &s)), told("");
    result("access", access(path, R_OK)), told("");
    fd = open(path, O_RDONLY | O_CREAT, 0600);
    result("open with O_CREAT", fd), told("");
    close(fd), told("closed");
    if (writes) {
        fd = open(path, O_WRONLY | O_TRUNC);
        result("open with O_TRUNC", fd), told("");
        close(fd), told("closed");
    }
    fd = open(path, O_RDONLY);
    int more = open(path, O_RDONLY);
    close(fd), close(more);
    told("opened twice, both closed");
    close(out), close(pipes[0]), close(pipes[1]);
}
int main(void) {
    static const char *const files[] = {
        "/proc/loadavg", "/proc/locks", "/proc/version", "/proc/sysvipc/msg", "/proc/self/stat", "/proc/self/maps",
        "/proc/self/comm", "/proc/self/environ", "/proc/self/mem", "/proc/self/fdinfo/0", "/proc/self/mounts",
        "/proc/self/net/dev", "/proc/self/net/unix", "/proc/sys/kernel/ostype", "/proc/sys/kernel/domainname",
        "/proc", "/proc/self", "/proc/self/fd", "/proc/self/net", "/proc/self/ns", "/proc/self/ns/uts", "/proc/sys",
        "/proc/sys/kernel", "/dev", "/dev/null", "/dev/zero", "/dev/full", "/dev/urandom", "/dev/ptmx", "/dev/pts",
        "/dev/tty",
    };
    static const int ways[] = {O_RDONLY, O_WRONLY, O_RDWR, O_PATH, O_RDONLY | O_DIRECTORY};
    static const struct {
        const char *path, *writes;
    } more[] = {
        {"/proc/loadavg", NULL}, {"/proc/self/stat", NULL}, {"/proc/self/comm", "x"}, {"/proc/sys/kernel/domainname", "(none)"},
        {"/proc/self/net/dev", NULL}, {"/dev/null", "x"}, {"/dev/zero", "x"}, {"/dev/full", "x"}, {"/proc/self/fd", NULL},
    };
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    for (size_t i = 0; i < sizeof files / sizeof *files; i++)
        for (size_t way = 0; way < sizeof ways / sizeof *ways; way++) {
            watch(files[i]);
            looked(files[i], ways[way]);
            unwatch();
        }
    fflush(stdout);
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) {
        watch(more[i].path);
        done(more[i].path, more[i].writes);
        unwatch();
        fflush(stdout);
    }
    unlink("/dev/shm/told");
    puts("end");
    return 0;
}
