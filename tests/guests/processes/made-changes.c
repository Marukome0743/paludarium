/* What watches hear of a change of a file the kernel makes in /proc or /dev
   (fsnotify_change), by its path, by a descriptor and by an O_PATH one. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static int on_it, on_directory;
static char watched[64];
static void inotify_told(int from) {
    char events[4096] __attribute__((aligned(8)));
    ssize_t n = read(from, events, sizeof events);
    int any = 0;
    for (char *at = events; n > 0 && at < events + n;) {
        struct inotify_event *e = (struct inotify_event *)at;
        if (e->len == 0 || strcmp(e->name, watched) == 0) printf(" %#x", e->mask), any = 1;
        at += sizeof *e + e->len;
    }
    if (!any) printf(" -");
}
static void told(const char *what, long r) {
    printf("  %s %d:", what, r < 0 ? -errno : 0);
    inotify_told(on_it);
    printf(" |");
    inotify_told(on_directory);
    puts("");
}
static int inotify_on(const char *path) {
    int fd = inotify_init1(IN_NONBLOCK);
    if (inotify_add_watch(fd, path, IN_ALL_EVENTS) < 0) printf("no watch of %s: %d\n", path, errno);
    return fd;
}
static void changed(const char *path, int flags) {
    char directory[64], link[64];
    struct stat st;
    struct timespec both[2] = {{1, 0}, {1, 0}}, first[2] = {{1, 0}, {0, UTIME_OMIT}}, last[2] = {{0, UTIME_OMIT}, {1, 0}}, none[2] = {{0, UTIME_OMIT}, {0, UTIME_OMIT}};
    long r;
    strcpy(directory, path);
    char *at = strrchr(directory, '/');
    strcpy(watched, at + 1), *at = 0;
    puts(path);
    if (stat(path, &st)) { printf(" stat %d\n", errno); return; }
    on_it = inotify_on(path), on_directory = inotify_on(directory);
    r = truncate(path, 0), told("truncate", r);
    r = truncate(path, 5), told("truncate to 5", r);
    r = truncate(path, -1), told("truncate to -1", r);
    r = chmod(path, st.st_mode & 07777), told("chmod", r);
    r = chown(path, st.st_uid, st.st_gid), told("chown", r);
    r = chown(path, -1, -1), told("chown of neither", r);
    r = utimensat(AT_FDCWD, path, NULL, 0), told("utimensat now", r);
    r = utimensat(AT_FDCWD, path, both, 0), told("utimensat", r);
    r = utimensat(AT_FDCWD, path, first, 0), told("utimensat of the access", r);
    r = utimensat(AT_FDCWD, path, last, 0), told("utimensat of the change", r);
    r = utimensat(AT_FDCWD, path, none, 0), told("utimensat of neither", r);
    int fd = open(path, flags | O_NONBLOCK | O_NOCTTY);
    told("open", fd);
    r = ftruncate(fd, 0), told("ftruncate", r);
    r = fchmod(fd, st.st_mode & 07777), told("fchmod", r);
    r = fchown(fd, st.st_uid, st.st_gid), told("fchown", r);
    r = futimens(fd, NULL), told("futimens", r);
    r = fallocate(fd, 0, 0, 1), told("fallocate", r);
    sprintf(link, "/proc/self/fd/%d", fd);
    r = truncate(link, 0), told("truncate by its link", r);
    r = chmod(link, st.st_mode & 07777), told("chmod by its link", r);
    r = close(fd), told("closed", r);
    fd = open(path, O_PATH);
    r = fchownat(fd, "", st.st_uid, st.st_gid, AT_EMPTY_PATH), told("fchownat of an O_PATH", r);
    r = syscall(SYS_fchmodat2, fd, "", st.st_mode & 07777, AT_EMPTY_PATH), told("fchmodat2 of an O_PATH", r);
    r = utimensat(fd, "", NULL, AT_EMPTY_PATH), told("utimensat of an O_PATH", r);
    close(fd), close(on_it), close(on_directory);
}
int main(void) {
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    changed("/proc/self/comm", O_RDWR);
    changed("/proc/self/stat", O_RDONLY);
    changed("/proc/self/net/unix", O_RDONLY);
    changed("/proc/sys/kernel/random/poolsize", O_RDONLY);
    changed("/proc/sys/kernel/domainname", O_RDWR);
    changed("/proc/loadavg", O_RDONLY);
    changed("/proc/self/fd", O_RDONLY);
    changed("/proc/self/ns/uts", O_RDONLY);
    changed("/dev/full", O_RDWR);
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    grantpt(master), unlockpt(master);
    changed(ptsname(master), O_RDWR);
    changed("/dev/pts/ptmx", O_RDWR);
    puts("end");
    return 0;
}
