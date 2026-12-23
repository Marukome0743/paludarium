/* Each claim of the review of #1952. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/resource.h>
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
static int make(const char *n, const char *t) { int fd = open(n, O_RDWR | O_CREAT | O_EXCL, 0644); if (fd < 0 || write(fd, t, strlen(t)) < 0) printf("make %s %d\n", n, errno); return fd; }
static void tell(const char *what, int fd) {
    char t[32] = ""; struct stat s = {0}; ssize_t n = 0;
    if (fd >= 0) { fstat(fd, &s); n = pread(fd, t, 31, 0); if (n < 0) n = 0; t[n] = 0; }
    printf("%s: %d \"%s\" links %d size %d flags %o\n", what, fd < 0 ? fd : 0, t, (int)s.st_nlink, (int)s.st_size, fd < 0 ? 0 : fcntl(fd, F_GETFL));
    fflush(stdout); if (fd >= 0) close(fd);
}
static void tmpfs(const char *at) { if (mount("t", at, "tmpfs", 0, NULL)) printf("mount %s %d\n", at, errno); }
static int group_root; static struct handle group_h; static int group_fd;
static void *later(void *x) { (void)x; usleep(200000); tell("leader gone, removed", by(group_root, &group_h, O_RDONLY)); exit(0); }
static void quiet(int s) { (void)s; }
static void child(void (*f)(int), int root) { fflush(stdout); pid_t p = fork(); if (!p) { signal(SIGALRM, quiet); f(root); fflush(stdout); _exit(0); } waitpid(p, NULL, 0); }
static void leader(int root) { group_root = root; group_fd = make("lead", "leader"); group_h = handle_of(root, "lead"); unlink("lead"); pthread_t t; pthread_create(&t, NULL, later, NULL); pthread_exit(NULL); }
static void landlock(int root) {
    int keep = make("dir/ruled", "ruled"), other = make("free", "free"); struct handle a = handle_of(root, "dir/ruled"), b = handle_of(root, "free");
    unsigned long long attr = 1 << 2; /* READ_FILE */
    int rs = syscall(444, &attr, 8, 0); struct __attribute__((packed)) { unsigned long long a; int fd; } rule = {1 << 2, open("dir", O_PATH)};
    if (syscall(445, rs, 1, &rule, 0)) printf("rule %d\n", errno);
    unlink("dir/ruled"); unlink("free");
    if (syscall(446, rs, 0)) printf("restrict %d\n", errno);
    tell("landlock, removed below the rule", by(root, &a, O_RDONLY)); tell("landlock, removed elsewhere", by(root, &b, O_RDONLY));
    close(keep); close(other);
}
static void slots(int root) {
    int fd = make("slots", "slots"); struct handle h = handle_of(root, "slots"); unlink("slots");
    struct rlimit r = {70000, 70000}; setrlimit(RLIMIT_NOFILE, &r); dup2(fd, 5000);
    int s = open("/proc/sys/fs/nr_open", O_RDWR); char was[32] = ""; ssize_t n = read(s, was, 31);
    if (pwrite(s, "1024", 4, 0) < 0) printf("nr_open %d\n", errno);
    tell("nr_open lowered, removed", by(root, &h, O_RDONLY)); if (pwrite(s, was, n, 0) < 0) printf("back %d\n", errno);
}
static void fifo(int root) {
    mkfifo("fifo", 0600); int rw = open("fifo", O_RDWR), p = open("fifo", O_PATH); struct handle h = handle_of(root, "fifo"); unlink("fifo");
    alarm(2); struct sigaction sa = {.sa_handler = quiet}; sigaction(SIGALRM, &sa, NULL);
    int o = by(root, &h, O_PATH); printf("fifo, path: %d flags %o\n", o < 0 ? o : 0, o < 0 ? 0 : fcntl(o, F_GETFL)); close(o);
    close(rw); alarm(2);
    int r = by(root, &h, O_RDONLY | O_NONBLOCK), w = by(root, &h, O_WRONLY | O_NONBLOCK); char b[4] = "";
    int wrote = w < 0 ? w : (int)write(w, "ab", 2), got = r < 0 ? r : (int)read(r, b, 3);
    printf("fifo held by a path only: read %d write %d wrote %d got %d\n", r < 0 ? r : 0, w < 0 ? w : 0, wrote, got); close(p);
}
int main(void) {
    char dir[] = "/tmp/review-XXXXXX"; umask(0);
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) printf("ns %d\n", errno);
    if (!mkdtemp(dir)) return 1;
    tmpfs(dir); if (chdir(dir)) return 1;
    int root = open(".", O_RDONLY | O_DIRECTORY); mkdir("dir", 0755);
    /* 3: covered and detached anchors; same inode numbers on both. */
    mkdir("m", 0755); tmpfs("m"); int f = make("m/a", "lower"); int low = open("m", O_RDONLY | O_DIRECTORY); struct handle a = handle_of(low, "a");
    struct handle own = handle_of(low, ""); close(f); tmpfs("m"); close(make("m/a", "upper")); struct stat s1, s2; stat("m/a", &s2); fstatat(low, "a", &s1, 0);
    printf("same number %d\n", s1.st_ino == s2.st_ino);
    tell("covered anchor", by(low, &a, O_RDONLY));
    int k = openat(low, "a", O_RDONLY); unlinkat(low, "a", 0); tell("covered anchor, removed", by(low, &a, O_RDONLY)); close(k);
    tell("covered anchor, itself", by(low, &own, O_RDONLY | O_DIRECTORY));
    umount("m"); umount2("m", MNT_DETACH); close(make("m/a", "under")); tell("detached anchor, removed", by(low, &a, O_RDONLY)); unlink("m/a");
    /* 5: the old name's path now leads to another mount's file. */
    mkdir("n", 0755); tmpfs("n"); k = make("n/x", "kept"); int nr = open("n", O_RDONLY | O_DIRECTORY); struct handle x = handle_of(nr, "x"); struct stat kx; fstat(k, &kx); unlink("n/x");
    mkdir("o", 0755); mkdir("o/d", 0755); tmpfs("o/d"); tmpfs("n"); int z = make("n/x", "replacement"); struct stat zx; fstat(z, &zx); printf("same number %d\n", zx.st_ino == kx.st_ino);
    tell("replaced name", by(nr, &x, O_RDONLY)); char l[40]; snprintf(l, 40, "/proc/self/fd/%d", k); tell("replaced name, by its link", open(l, O_RDONLY)); close(z); umount("n"); umount2("n", MNT_DETACH);
    /* 6: a refused open with O_TRUNC. */
    k = make("t", "content"); struct handle t = handle_of(root, "t"); unlink("t"); mount(NULL, ".", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL);
    tell("read-only, truncate", by(root, &t, O_RDONLY | O_TRUNC)); tell("read-only, write", by(root, &t, O_WRONLY | O_TRUNC)); struct stat ts; fstat(k, &ts); printf("size after %d\n", (int)ts.st_size);
    mount(NULL, ".", NULL, MS_REMOUNT | MS_BIND, NULL); close(k);
    /* 11: the first hard link hidden. */
    mkdir("a", 0755); mkdir("b", 0755); close(make("a/h", "linked")); link("a/h", "b/h"); struct handle h = handle_of(root, "b/h"); tmpfs("a"); tell("first link covered", by(root, &h, O_RDONLY)); umount("a");
    /* 12: a mapping made after the unlink. */
    k = make("map", "mapped"); struct handle m = handle_of(root, "map"); unlink("map"); void *p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, k, 0); close(k); tell("mapped after its removal", by(root, &m, O_RDONLY));
    munmap(p, 4096); tell("then unmapped", by(root, &m, O_RDONLY));
    k = make("priv", "private"); m = handle_of(root, "priv"); unlink("priv"); p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, k, 0); close(k); tell("mapped private after", by(root, &m, O_RDONLY)); munmap(p, 4096);
    mkdir("cwd", 0755); int cd = open("cwd", O_RDONLY | O_DIRECTORY); m = handle_of(root, "cwd"); rmdir("cwd"); fchdir(cd); close(cd); tell("working folder after its removal", by(root, &m, O_RDONLY | O_DIRECTORY)); if (chdir(dir)) printf("chdir\n");
    /* 13 */
    symlink("dir", "sym"); k = open("sym", O_PATH | O_NOFOLLOW); printf("link descriptor flags %o\n", fcntl(k, F_GETFL)); m = handle_of(root, "sym");
    int q = by(root, &m, O_PATH | O_NOFOLLOW); printf("link by handle %d flags %o\n", q < 0 ? q : 0, fcntl(q, F_GETFL)); unlink("sym"); q = by(root, &m, O_PATH | O_NOFOLLOW); printf("removed link by handle %d flags %o\n", q < 0 ? q : 0, fcntl(q, F_GETFL)); q = by(root, &m, O_PATH); printf("removed link by handle %d flags %o\n", q < 0 ? q : 0, fcntl(q, F_GETFL));
    child(fifo, root); child(slots, root); child(leader, root); child(landlock, root);
    chdir("/"); umount2(dir, MNT_DETACH); rmdir(dir); return 0;
}
