#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
static int fd;
static pid_t pid;
static long r(long v) { return v < 0 ? -errno : v; }
static void calls(const char *name) {
    struct stat s; struct statfs f; char buf[64];
    printf("%s:", name);
    printf(" stat %ld", r(stat(name, &s)));
    printf(" truncate %ld", r(truncate(name, 3)));
    printf(" chmod %ld", r(chmod(name, 0640)));
    printf(" utimes %ld", r(utimes(name, 0)));
    printf(" statfs %ld", r(statfs(name, &f)));
    printf(" open %ld", r(open(name, O_RDONLY)) >= 0 ? 0L : r(-1));
    printf(" readlink %ld", r(readlink(name, buf, sizeof buf)));
    printf(" listxattr %ld", r(listxattr(name, buf, sizeof buf)));
    printf(" link %ld\n", r(linkat(AT_FDCWD, name, AT_FDCWD, "linked", AT_SYMLINK_FOLLOW)));
    unlink("linked");
}
static void *other(void *a) {
    char p[80];
    usleep(200000);
    calls("/proc/self/fd/3");
    calls("/proc/thread-self/fd/3");
    snprintf(p, sizeof p, "/proc/%d/fd/3", pid); calls(p);
    snprintf(p, sizeof p, "/proc/self/task/%ld/fd/3", (long)syscall(SYS_gettid)); calls(p);
    snprintf(p, sizeof p, "/proc/%d/task/%d/fd/3", pid, pid); calls(p);
    fflush(stdout);
    _exit(0);
    return a;
}
int main(void) {
    char dir[] = "/tmp/lg-XXXXXX";
    mkdtemp(dir); chdir(dir);
    fd = open("file", O_CREAT | O_RDWR, 0644);
    if (fd != 3) return 2;
    pid_t child = fork();
    if (!child) {
        pthread_t t;
        pid = getpid();
        pthread_create(&t, 0, other, 0);
        syscall(SYS_exit, 0);
    }
    int st; waitpid(child, &st, 0);
    return st ? 1 : 0;
}
