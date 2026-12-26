/* What keeps a mount in use: umount2 of it is EBUSY while a file on it is open,
 * however it was opened, or a program from it runs, and 0 once that is over. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

/* From <linux/openat2.h>, which musl has not. */
struct open_how {
    unsigned long long flags, mode, resolve;
};
#define RESOLVE_NO_XDEV 0x01
#define RESOLVE_NO_MAGICLINKS 0x02
#define RESOLVE_BENEATH 0x08
#define RESOLVE_IN_ROOT 0x10

static void check(const char *what, int failed) {
    if (failed) printf("%s: %d\n", what, errno);
}
struct way {
    const char *name, *path;
    int flags;
    char then;
};
/* then: 'l' opens the file again by its descriptor's link and closes the
 * first, 'n' does without waiting, 'r' removes it. */
static const struct way ways[] = {
    {"a file", "m/f", O_RDONLY, 0},
    {"a file to write", "m/f", O_RDWR, 0},
    {"a file, neither read nor written", "m/f", 3, 0},
    {"a file made", "m/new", O_RDWR | O_CREAT, 0},
    {"a file made alone", "m/new", O_RDWR | O_CREAT | O_EXCL, 0},
    {"a file as a path", "m/f", O_PATH, 0},
    {"a file by a descriptor's link", "m/f", O_RDONLY, 'l'},
    {"a file by a path's link", "m/f", O_PATH, 'l'},
    {"a removed file", "m/f", O_RDONLY, 'r'},
    {"an unnamed file", "m", O_RDWR | O_TMPFILE, 0},
    {"a folder", "m", O_RDONLY | O_DIRECTORY, 0},
    {"a folder as a path", "m", O_PATH, 0},
    {"a fifo as a path", "m/fifo", O_PATH, 0},
    {"a fifo to read", "m/fifo", O_RDONLY | O_NONBLOCK, 0},
    {"a fifo for both", "m/fifo", O_RDWR | O_NONBLOCK, 0},
    {"a fifo by a path's link", "m/fifo", O_PATH, 'n'},
    {"a removed fifo", "m/fifo", O_RDONLY | O_NONBLOCK, 'r'},
    {"a socket as a path", "m/socket", O_PATH, 0},
    {"a symbolic link", "m/link", O_PATH | O_NOFOLLOW, 0},
    {"a symbolic link to nothing", "m/nothing", O_PATH | O_NOFOLLOW, 0},
    {"by a symbolic link", "m/link", O_RDONLY, 0},
    {"by a symbolic link elsewhere", "to-f", O_RDONLY, 0},
    {"made by a symbolic link elsewhere", "to-new", O_RDWR | O_CREAT, 0},
};
static void in_use(const struct way *way) {
    check("tmpfs", mount("t", "m", "tmpfs", 0, NULL));
    check("files", mknod("m/f", S_IFREG | 0644, 0) || mkfifo("m/fifo", 0644) || mknod("m/socket", S_IFSOCK | 0644, 0) ||
                       symlink("f", "m/link") || symlink("/none", "m/nothing"));
    int fd = open(way->path, way->flags, 0600);
    check("open", fd < 0);
    if (way->then == 'l' || way->then == 'n') {
        char link[40];
        snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
        int again = open(link, way->then == 'n' ? O_RDONLY | O_NONBLOCK : way->flags & O_PATH ? O_RDONLY : O_PATH);
        check("open again", again < 0 || close(fd));
        fd = again;
    }
    if (way->then == 'r') check("remove", unlink(way->path));
    int open_ = umount2("m", 0) ? errno : 0;
    check("close", close(fd));
    int closed = open_ && umount2("m", 0) ? errno : 0;
    printf("%s: %d, closed %d\n", way->name, open_, closed);
}
/* Takes every mount under /old off, the last one first. */
static void strip(void) {
    static char lines[1 << 16], at[256][256];
    int left = 0;
    for (int round = 0; round < 8; round++) {
        int info = open("/proc/self/mountinfo", O_RDONLY), n = 0;
        size_t got = 0;
        for (ssize_t r; (r = read(info, lines + got, sizeof lines - 1 - got)) > 0;) got += (size_t)r;
        lines[got] = 0;
        close(info);
        for (char *line = strtok(lines, "\n"); line && n < 256; line = strtok(NULL, "\n"))
            if (sscanf(line, "%*d %*d %*s %*s %255s", at[n]) == 1 && !strncmp(at[n], "/old/", 5)) n++;
        left = n;
        if (!n) break;
        while (n-- > 0) umount2(at[n], MNT_DETACH);
    }
    if (left) printf("mounts left under the old root: %d\n", left);
}
/* The mount namespace's old root after pivot_root, with a file opened before
 * the new one was mounted, before it became the root, or since. */
static void old_root(const char *name, const char *path, int flags, int when) {
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = -1;
        check("unshare", unshare(CLONE_NEWNS));
        if (path && when == 0) fd = open(path, flags);
        check("tmpfs", mount("t", "m", "tmpfs", 0, NULL));
        if (path && when == 1) fd = open(path, flags);
        check("folders", mkdir("m/old", 0755) || mkdir("m/proc", 0755));
        check("proc", mount("/proc", "m/proc", NULL, MS_BIND | MS_REC, NULL));
        check("pivot_root", (int)syscall(SYS_pivot_root, "m", "m/old") || chdir("/"));
        if (path && when == 2) {
            char late[80];
            snprintf(late, sizeof late, "/old%s", path);
            fd = open(late, flags);
        }
        if (path) check("open", fd < 0);
        strip();
        int open_ = umount2("/old", 0) ? errno : 0;
        if (path) check("close", close(fd));
        int closed = open_ && umount2("/old", 0) ? errno : 0;
        printf("the old root, %s, opened %d: %d, closed %d\n", name, when, open_, closed);
        fflush(stdout);
        _exit(0);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid || status) printf("a child ended with %#x\n", (unsigned)status);
}
static void old_roots(void) {
    /* On the root itself: /tmp may be a mount of its own. */
    static const char file[] = "/mount-in-use-kept", to[] = "/mount-in-use-to";
    old_root("nothing", NULL, 0, 0);
    check("file", mknod(file, S_IFREG | 0644, 0) || symlink(file, to));
    for (int when = 0; when < 3; when++) {
        old_root("a file", file, O_RDONLY, when);
        old_root("a file as a path", file, O_PATH, when);
        old_root("a folder", "/", O_RDONLY | O_DIRECTORY, when);
        old_root("a symbolic link", to, O_PATH | O_NOFOLLOW, when);
    }
    check("remove", unlink(file) || unlink(to));
}
/* A program from the mount, which runs until it is told to end. */
static void program(void) {
    static char bytes[1 << 16];
    static char *const with[] = {"HELD_PROGRAM=1", NULL};
    int gate[2], ready[2], status = 0;
    char c;
    ssize_t n;
    check("tmpfs", mount("t", "m", "tmpfs", 0, NULL));
    int from = open("/proc/self/exe", O_RDONLY), to = open("m/program", O_WRONLY | O_CREAT, 0755);
    while ((n = read(from, bytes, sizeof bytes)) > 0) check("copy", write(to, bytes, (size_t)n) != n);
    check("copied", from < 0 || to < 0 || n < 0 || close(from) || close(to));
    check("pipes", pipe(gate) || pipe(ready));
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        close(gate[1]);
        if (dup2(gate[0], 0) < 0 || dup2(ready[1], 1) < 0) _exit(4);
        execve("m/program", (char *[]){"program", NULL}, with);
        _exit(5);
    }
    close(gate[0]);
    close(ready[1]);
    check("program", pid < 0 || read(ready[0], &c, 1) != 1);
    int open_ = umount2("m", 0) ? errno : 0;
    close(gate[1]);
    close(ready[0]);
    if (pid < 0 || waitpid(pid, &status, 0) != pid || status) printf("the program ended with %#x\n", (unsigned)status);
    int closed = open_ && umount2("m", 0) ? errno : 0;
    printf("a program: %d, closed %d\n", open_, closed);
}
/* From a descriptor of a bind mount of /proc, or of a folder in it. */
static void of_proc(void) {
    static const struct { const char *from, *name; } files[] = {
        {"/proc", "uptime"}, {"/proc", "self/stat"}, {"/proc", "self/../uptime"}, {"/proc", "self"},
        {"/proc/self", "stat"}, {"/proc/self", "fd/../stat"},
    };
    static const struct { const char *name; unsigned long long resolve; } walks[] = {
        {"plain", 0}, {"no xdev", RESOLVE_NO_XDEV}, {"no magic links", RESOLVE_NO_MAGICLINKS},
        {"beneath", RESOLVE_BENEATH}, {"in root", RESOLVE_IN_ROOT},
    };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        printf("%s, %s:", files[i].from, files[i].name);
        for (size_t j = 0; j < sizeof walks / sizeof *walks; j++) {
            struct open_how how = {.flags = O_RDONLY, .resolve = walks[j].resolve};
            check("bind", mount(files[i].from, "m", NULL, MS_BIND, NULL));
            int dir = open("m", O_RDONLY | O_DIRECTORY);
            int fd = (int)syscall(SYS_openat2, dir, files[i].name, &how, sizeof how);
            if (fd < 0) printf(" (%d)", errno);
            check("close", close(dir));
            int open_ = umount2("m", 0) ? errno : 0;
            if (fd >= 0) close(fd);
            int closed = open_ && umount2("m", 0) ? errno : 0;
            printf(" %s %d,%d", walks[j].name, open_, closed);
        }
        puts("");
    }
    /* One open to write keeps the mount from becoming read-only too. */
    static const int modes[] = {O_RDONLY, O_WRONLY, O_RDWR, O_PATH};
    for (size_t i = 0; i < sizeof modes / sizeof *modes; i++) {
        const unsigned long remount = MS_REMOUNT | MS_BIND | MS_RDONLY;
        check("bind", mount("/proc", "m", NULL, MS_BIND, NULL));
        int fd = open("m/self/comm", modes[i]);
        check("comm", fd < 0);
        int open_ = mount(NULL, "m", NULL, remount, NULL) ? errno : 0;
        check("close", close(fd));
        int closed = mount(NULL, "m", NULL, remount, NULL) ? errno : 0;
        fd = open("m/self/comm", O_WRONLY);
        printf("comm %d made read-only: %d, closed %d, then %d\n", (int)i, open_, closed, fd < 0 ? errno : 0);
        if (fd >= 0) close(fd);
        check("umount", umount2("m", 0));
    }
}

int main(void) {
    char c, dir[] = "/tmp/mount-in-use-XXXXXX";
    alarm(60);
    if (getenv("HELD_PROGRAM")) return write(1, "x", 1) != 1 || read(0, &c, 1) != 0;
    umask(0);
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) {
        printf("no mount namespace: %d\n", errno);
        return 1;
    }
    if (!mkdtemp(dir) || chdir(dir)) return 1;
    check("folder", mkdir("m", 0755) || symlink("m/f", "to-f") || symlink("m/new", "to-new"));
    for (size_t i = 0; i < sizeof ways / sizeof *ways; i++) in_use(&ways[i]);
    program();
    of_proc();
    old_roots();
    if (unlink("to-f") || unlink("to-new") || rmdir("m") || chdir("/") || rmdir(dir)) printf("left something: %d\n", errno);
    puts("done");
    return 0;
}
