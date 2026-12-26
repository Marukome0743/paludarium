/* What the kernel's own files answer to calls that few files take: ioctls of
   the character devices of /dev, new times, modes and owners of open files of
   /proc and /dev/pts, and the links of a FIFO that is open. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define COUNT(a) (sizeof(a) / sizeof(a)[0])

static int failed(long result) { return result < 0 ? errno : 0; }

/* The commands of random(4) by number, as musl has no header of them. */
static const struct {
    const char *name;
    unsigned long command;
} commands[] = {
    {"none", 0},          {"unknown", 0x1234},   {"TCGETS", 0x5401},          {"TIOCGWINSZ", 0x5413},
    {"FIONREAD", 0x541b}, {"FIOQSIZE", 0x5460},  {"FIGETBSZ", 2},             {"FIBMAP", 1},
    {"BLKGETSIZE", 0x1260}, {"RNDGETENTCNT", 0x80045200}, {"RNDADDTOENTCNT", 0x40045201}, {"RNDGETPOOL", 0x80085202},
    {"random 0x5205", 0x5205}, {"RNDRESEEDCRNG", 0x5207}, {"random 0x5208", 0x5208},
};

static void devices(const char *who) {
    static const char *const names[] = {"null", "zero", "full", "random", "urandom"};
    for (unsigned d = 0; d < COUNT(names); d++) {
        char path[32];
        snprintf(path, sizeof path, "/dev/%s", names[d]);
        int fd = open(path, O_RDONLY), place = open(path, O_PATH);
        for (unsigned i = 0; i < COUNT(commands); i++) {
            /* A count below zero, which adds nothing. */
            long long value[8] = {commands[i].command == 0x40045201 ? -1 : 0};
            int got = failed(ioctl(fd, commands[i].command, value));
            int nowhere = failed(ioctl(fd, commands[i].command, NULL));
            printf("%s %s %s: %d, nowhere %d, by its place %d\n", who, names[d], commands[i].name, got, nowhere,
                   failed(ioctl(place, commands[i].command, value)));
        }
        close(fd);
        close(place);
    }
}

/* Every change of `fd`, and what its status then shows of it. */
static void changes(const char *who, const char *name, int fd) {
    static const struct {
        const char *name;
        struct timespec times[2];
    } times[] = {
        {"now", {{0, UTIME_NOW}, {0, UTIME_NOW}}},   {"1000", {{1000, 0}, {1000, 0}}},
        {"accessed", {{2000, 0}, {0, UTIME_OMIT}}},  {"changed", {{0, UTIME_OMIT}, {3000, 0}}},
        {"one now", {{0, UTIME_NOW}, {0, UTIME_OMIT}}}, {"none", {{0, UTIME_OMIT}, {0, UTIME_OMIT}}},
    };
    if (fd < 0) {
        printf("%s %s: open %d\n", who, name, errno);
        return;
    }
    for (unsigned i = 0; i < COUNT(times); i++) {
        int got = failed(futimens(fd, times[i].times));
        struct stat stat = {0};
        int status = failed(fstat(fd, &stat));
        long at = (long)stat.st_mtim.tv_sec;
        printf("%s %s, %s: %d, status %d modified %ld\n", who, name, times[i].name, got, status, at > 5000 ? -1 : at);
    }
    struct stat stat = {0}, after = {0};
    fstat(fd, &stat);
    int same = failed(fchmod(fd, stat.st_mode & 07777));
    int mode = failed(fchmod(fd, 0400));
    fstat(fd, &after);
    printf("%s %s: own mode %d, mode 0400 %d %o", who, name, same, mode, after.st_mode);
    fchmod(fd, stat.st_mode & 07777);
    int none = failed(fchown(fd, -1, -1));
    int owner = failed(fchown(fd, 7, 8));
    fstat(fd, &after);
    printf(", no owner %d, owner 7 %d %u %u\n", none, owner, after.st_uid, after.st_gid);
    if (!owner) fchown(fd, stat.st_uid, stat.st_gid);
}

static void files(const char *who) {
    static const char *const names[] = {
        "/proc/net/dev", "/proc/net/tcp", "/proc/net",     "/proc/self/net", "/proc/net/stat",      "/proc/uptime",
        "/proc/self/stat", "/proc/self", "/proc/self/task", "/proc/self/fd", "/proc/self/ns",       "/proc/self/ns/net",
        "/proc/sys/kernel/ostype", "/proc/sys/kernel", "/proc/sys/net/core", "/proc/self/attr", "/proc",
    };
    for (unsigned i = 0; i < COUNT(names); i++) {
        int fd = open(names[i], O_RDONLY);
        changes(who, names[i], fd);
        if (fd >= 0) close(fd);
    }
    int master = open("/dev/pts/ptmx", O_RDWR | O_NOCTTY);
    if (master < 0) master = open("/dev/ptmx", O_RDWR | O_NOCTTY);
    int slave = ioctl(master, TIOCGPTPEER, O_RDWR | O_NOCTTY);
    changes(who, "a slave", slave);
    changes(who, "its master", master);
    close(slave);
    close(master);
}

/* The links of a FIFO by each way it is open, once its names come and go. */
static void links(const char *when, const int *fds, unsigned count) {
    printf("%s:", when);
    for (unsigned i = 0; i < count; i++) {
        struct stat stat = {0};
        int got = failed(fstat(fds[i], &stat));
        printf(" %d/%u", got, (unsigned)stat.st_nlink);
    }
    printf("\n");
}

static void fifo(void) {
    char base[] = "/tmp/kernel-files-XXXXXX", again[32];
    if (!mkdtemp(base) || chdir(base) || mkdir("d", 0755) || mkfifo("p", 0600)) return;
    int fds[5] = {open("p", O_PATH), open("p", O_RDONLY | O_NONBLOCK), open("p", O_WRONLY), open("p", O_RDWR)};
    snprintf(again, sizeof again, "/proc/self/fd/%d", fds[0]);
    fds[4] = open(again, O_RDWR);
    links("a FIFO", fds, 5);
    printf("link %d\n", failed(link("p", "q")));
    links("two names", fds, 5);
    printf("link in d %d\n", failed(link("q", "d/r")));
    links("three names", fds, 5);
    printf("unlink %d\n", failed(unlink("p")));
    links("the first gone", fds, 5);
    printf("rename %d\n", failed(rename("q", "s")));
    links("renamed", fds, 5);
    printf("rename over %d\n", failed(rename("d/r", "s")));
    links("over its own name", fds, 5);
    close(open("f", O_CREAT | O_WRONLY, 0600));
    printf("a file over %d\n", failed(rename("f", "s")));
    links("under a file", fds, 5);
    unlink("d/r");
    links("no name", fds, 5);
    printf("link of the open %d\n", failed(linkat(AT_FDCWD, again, AT_FDCWD, "t", AT_SYMLINK_FOLLOW)));
    links("after that", fds, 5);
    for (unsigned i = 0; i < 5; i++) close(fds[i]);
    unlink("p"), unlink("q"), unlink("s"), unlink("t"), unlink("f"), rmdir("d");
    int ends[2];
    if (pipe(ends)) return;
    links("a pipe", ends, 2);
    close(ends[0]);
    close(ends[1]);
    if (chdir("/") || rmdir(base)) printf("left something: %d\n", errno);
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    alarm(45);
    devices("root");
    files("root");
    fifo();
    pid_t child = fork();
    if (child == 0) {
        if (setegid(65534) || seteuid(65534)) _exit(1);
        devices("nobody");
        files("nobody");
        _exit(0);
    }
    int status;
    waitpid(child, &status, 0);
    printf("nobody ended %d\n", status);
    puts("the end");
    return 0;
}
