/* What the first review probe left out. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
struct handle { unsigned bytes; int type; unsigned char id[128]; };
static struct handle handle_of(int at, const char *path) {
    struct handle h = {.bytes = 128}; int mount;
    if (syscall(SYS_name_to_handle_at, at, path, &h, &mount, *path ? 0 : AT_EMPTY_PATH)) printf("no handle %s %d\n", path, errno);
    return h;
}
static int by(int mount, struct handle *h, int flags) { long fd = syscall(SYS_open_by_handle_at, mount, h, flags); return fd < 0 ? -errno : (int)fd; }
static int through(int fd, int flags) { char l[40]; snprintf(l, 40, "/proc/self/fd/%d", fd); int o = open(l, flags); return o < 0 ? -errno : o; }
static void put(const char *n, const char *t) { int fd = open(n, O_WRONLY); if (fd < 0 || write(fd, t, strlen(t)) < 0) printf("put %s %d\n", n, errno); close(fd); }
static void shut(const char *what, int fd, int held) { struct stat s; fstat(held, &s); printf("%s: %d, size after %d\n", what, fd < 0 ? fd : 0, (int)s.st_size); if (fd >= 0) close(fd); fflush(stdout); }
static void copy(const char *from, const char *to) { char b[65536]; int i = open(from, O_RDONLY), o = open(to, O_CREAT | O_WRONLY, 0755); for (ssize_t n; (n = read(i, b, sizeof b)) > 0;) if (write(o, b, n) != n) exit(1); close(i); close(o); }
static void opens(const char *what, int root, struct handle *h, int held) {
    static const struct { const char *name; int flags; } how[] = {{"read, truncate", O_RDONLY | O_TRUNC}, {"write", O_WRONLY}, {"write, truncate", O_WRONLY | O_TRUNC}, {"path, truncate", O_PATH | O_TRUNC}};
    for (int i = 0; i < 4; i++) { char t[99]; snprintf(t, 99, "%s, handle, %s", what, how[i].name); shut(t, by(root, h, how[i].flags), held); snprintf(t, 99, "%s, link, %s", what, how[i].name); shut(t, through(held, how[i].flags), held); }
}
int main(int argc, char **argv) {
    if (argc > 1) { if (argv[1][0] == 'x') { if (write(1, "r", 1) != 1) return 1; for (;;) pause(); } return 0; }
    char dir[] = "/tmp/review2-XXXXXX"; umask(0); alarm(30);
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) printf("ns %d\n", errno);
    if (!mkdtemp(dir) || mount("t", dir, "tmpfs", 0, NULL) || chdir(dir)) return 1;
    int root = open(".", O_RDONLY | O_DIRECTORY);
    copy("/proc/self/exe", "prog"); int held = open("prog", O_RDONLY); struct handle h = handle_of(root, "prog"); int p[2]; char b; if (pipe(p)) return 1; fflush(stdout);
    pid_t c = fork(); if (!c) { dup2(p[1], 1); execl("prog", "prog", "x", (char *)NULL); _exit(1); } if (read(p[0], &b, 1) != 1) return 1;
    opens("running", root, &h, held); unlink("prog"); opens("running, removed", root, &h, held); kill(c, SIGKILL); waitpid(c, NULL, 0);
    int fd = open("f", O_CREAT | O_WRONLY, 0644); if (write(fd, "content", 7) != 7) return 1; close(fd); held = open("f", O_RDONLY); h = handle_of(root, "f"); unlink("f");
    printf("read-only %d\n", mount(NULL, ".", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL) ? errno : 0); opens("read-only", root, &h, held); mount(NULL, ".", NULL, MS_REMOUNT | MS_BIND, NULL); opens("writable", root, &h, held); close(held); printf("after its close %d\n", by(root, &h, O_RDONLY));
    /* A FIFO: a writer alone, then a path alone, opened again and again. */
    signal(SIGPIPE, SIG_IGN); mkfifo("fifo", 0600); int path = open("fifo", O_PATH); h = handle_of(root, "fifo"); unlink("fifo");
    printf("fifo no reader %d", by(root, &h, O_WRONLY | O_NONBLOCK)); int r = by(root, &h, O_RDONLY | O_NONBLOCK), again = by(root, &h, O_PATH), w = by(root, &h, O_WRONLY | O_NONBLOCK); struct stat a, z; fstat(r, &a); fstat(path, &z);
    printf(" read %d path %d write %d same %d links %d flags %o %o\n", r < 0 ? r : 0, again < 0 ? again : 0, w < 0 ? w : 0, a.st_ino == z.st_ino, (int)a.st_nlink, fcntl(r, F_GETFL), fcntl(again, F_GETFL)); close(r); printf("fifo, reader closed: write %d", write(w, "a", 1) < 0 ? errno : 0); close(w); close(again); close(path); printf(" all closed %d\n", by(root, &h, O_PATH));
    mkfifo("fifo", 0600); r = open("fifo", O_RDWR); h = handle_of(root, "fifo"); unlink("fifo"); again = by(root, &h, O_PATH); close(r); r = by(root, &h, O_RDONLY | O_NONBLOCK); printf("fifo held by a handle's path: %d", r < 0 ? r : 0); close(r); close(again); printf(" then %d\n", by(root, &h, O_PATH));
    /* Exec with strict overcommit: the stack's first page or the strings. */
    fflush(stdout); char was[8] = "", kb[32] = ""; fd = open("/proc/sys/vm/overcommit_memory", O_RDONLY); if (read(fd, was, 7) < 1) return 1; close(fd); fd = open("/proc/sys/vm/overcommit_kbytes", O_RDONLY); if (read(fd, kb, 31) < 1) return 1; close(fd); copy("/proc/self/exe", "run");
    c = fork(); if (!c) { char *args[] = {"run", "y", NULL}, **bad = (char **)8; put("/proc/sys/vm/overcommit_kbytes", "4"); put("/proc/sys/vm/overcommit_memory", "2");
        int e[6]; execve("run", bad, NULL); e[0] = errno; execve("run", args, (char **)8); e[1] = errno; execve("run", args, NULL); e[2] = errno; execve("missing", bad, NULL); e[3] = errno; syscall(SYS_execveat, AT_FDCWD, "run", bad, NULL, 0x10000); e[4] = errno; syscall(SYS_execveat, AT_FDCWD, "run", args, NULL, 0x10000); e[5] = errno;
        put("/proc/sys/vm/overcommit_memory", was); printf("strict: bad argv %d bad envp %d good %d missing %d check, bad argv %d check, good %d\n", e[0], e[1], e[2], e[3], e[4], e[5]); fflush(stdout); _exit(0); }
    waitpid(c, NULL, 0); put("/proc/sys/vm/overcommit_memory", was); if (atoi(kb)) put("/proc/sys/vm/overcommit_kbytes", kb);
    chdir("/"); umount2(dir, MNT_DETACH); rmdir(dir); return 0;
}
