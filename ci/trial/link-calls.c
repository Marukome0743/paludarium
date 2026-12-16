#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <utime.h>
struct open_how { uint64_t flags, mode, resolve; };
#define RESOLVE_NO_XDEV 1
#define RESOLVE_NO_MAGICLINKS 2
#define RESOLVE_NO_SYMLINKS 4
static void need(long r, const char *w) { if (r < 0) { printf("SETUP %s: errno %d\n", w, errno); exit(1); } }
static const char *object, *way;
static void out(const char *call, long r) { if (r < 0) printf("%s | %s | %s: errno %d\n", object, call, way, errno); else printf("%s | %s | %s: %ld\n", object, call, way, r); }
static char top[] = "/tmp/link-calls-XXXXXX";
static int fd_;
static void type(const char *call, int r, mode_t m) { out(call, r < 0 ? r : (long)(m >> 12)); }
static void calls(const char *p, int root) {
    struct stat st; struct stat held; struct statfs sf; struct statx sx; char b[300];
    fstat(fd_, &held);
    type("stat", stat(p, &st), st.st_mode);
    if (!stat(p, &st)) out("stat, same inode", st.st_ino == held.st_ino && st.st_dev == held.st_dev);
    type("lstat", lstat(p, &st), st.st_mode);
    type("fstatat NOFOLLOW", fstatat(AT_FDCWD, p, &st, AT_SYMLINK_NOFOLLOW), st.st_mode);
    type("statx", statx(AT_FDCWD, p, 0, STATX_BASIC_STATS, &sx), sx.stx_mode);
    int r = statfs(p, &sf); out("statfs", r < 0 ? r : sf.f_type == 0x9fa0);
    out("access R", access(p, R_OK)); out("access W", access(p, W_OK)); out("access X", access(p, X_OK));
    out("faccessat2 NOFOLLOW", syscall(439, AT_FDCWD, p, R_OK, AT_SYMLINK_NOFOLLOW));
    r = readlink(p, b, sizeof b - 1); if (r > 0) { b[r] = 0; char *c = strstr(b, top); out("readlink, in the directory", c != 0 || 0); } else out("readlink", r);
    int f;
#define OPEN(n, e) f = (e); out(n, f < 0 ? f : 0); if (f >= 0) close(f);
    OPEN("open R", open(p, O_RDONLY | O_NONBLOCK)) OPEN("open W", open(p, O_WRONLY | O_NONBLOCK)) OPEN("open PATH", open(p, O_PATH)) OPEN("open PATH NOFOLLOW", open(p, O_PATH | O_NOFOLLOW)) OPEN("open NOFOLLOW", open(p, O_RDONLY | O_NOFOLLOW | O_NONBLOCK)) OPEN("open DIRECTORY", open(p, O_RDONLY | O_DIRECTORY)) OPEN("open CREAT", open(p, O_RDWR | O_CREAT | O_NONBLOCK, 0600)) OPEN("open CREAT EXCL", open(p, O_RDWR | O_CREAT | O_EXCL, 0600)) OPEN("open TRUNC", open(p, O_WRONLY | O_TRUNC | O_NONBLOCK)) OPEN("open TMPFILE", open(p, O_TMPFILE | O_RDWR, 0600)) if (!S_ISFIFO(held.st_mode)) { OPEN("creat", creat(p, 0600)) }
    struct open_how how = { .flags = O_PATH }; OPEN("openat2", syscall(437, AT_FDCWD, p, &how, sizeof how)) how.resolve = RESOLVE_NO_MAGICLINKS; OPEN("openat2 NO_MAGICLINKS", syscall(437, AT_FDCWD, p, &how, sizeof how)) how.resolve = RESOLVE_NO_SYMLINKS; OPEN("openat2 NO_SYMLINKS", syscall(437, AT_FDCWD, p, &how, sizeof how)) how.resolve = RESOLVE_NO_XDEV; OPEN("openat2 NO_XDEV", syscall(437, AT_FDCWD, p, &how, sizeof how))
    mode_t old = held.st_mode & 07777;
    out("chmod", chmod(p, 0700)); fstat(fd_, &st); out("its mode", st.st_mode & 07777); chmod(p, old);
    out("fchmodat2 NOFOLLOW", syscall(452, AT_FDCWD, p, 0700, AT_SYMLINK_NOFOLLOW));
    out("chown", chown(p, getuid(), getgid())); out("lchown", lchown(p, getuid(), getgid())); out("fchownat", fchownat(AT_FDCWD, p, -1, -1, 0)); if (!root) out("chown to root", chown(p, 0, 0)); else { out("chown to another", chown(p, 1234, 1235)); fstat(fd_, &st); out("its owner", st.st_uid); out("its group", st.st_gid); out("fchownat to another", fchownat(AT_FDCWD, p, 1236, -1, 0)); fstat(fd_, &st); out("its owner then", st.st_uid); fchownat(AT_FDCWD, p, held.st_uid, held.st_gid, 0); }
    struct timespec t[2] = { { 5, 0 }, { 6, 0 } }; struct timeval tv[2] = { { 7, 0 }, { 8, 0 } }; struct utimbuf ub = { 9, 10 };
    out("utimensat", syscall(SYS_utimensat, AT_FDCWD, p, t, 0)); fstat(fd_, &st); out("its mtime", st.st_mtime < 100 ? st.st_mtime : 999);
    out("utimensat NOFOLLOW", syscall(SYS_utimensat, AT_FDCWD, p, t, AT_SYMLINK_NOFOLLOW)); out("utimes", utimes(p, tv)); out("utime", utime(p, &ub)); fstat(fd_, &st); out("its mtime then", st.st_mtime < 100 ? st.st_mtime : 999);
    out("setxattr", setxattr(p, "user.a", "xy", 2, 0)); out("getxattr", getxattr(p, "user.a", b, 9)); r = listxattr(p, b, 300); out("listxattr, any", r < 0 ? r : 0); out("removexattr", removexattr(p, "user.a"));
    out("lsetxattr", lsetxattr(p, "user.a", "xy", 2, 0)); out("lgetxattr", lgetxattr(p, "user.a", b, 9)); r = llistxattr(p, b, 300); out("llistxattr", r < 0 ? r : 0); out("lremovexattr", lremovexattr(p, "user.a"));
    out("truncate", truncate(p, 3)); fstat(fd_, &st); if (S_ISREG(st.st_mode)) out("its size", st.st_size);
    unlink("linked"); out("link", link(p, "linked")); unlink("linked"); out("linkat FOLLOW", linkat(AT_FDCWD, p, AT_FDCWD, "linked", AT_SYMLINK_FOLLOW)); out("linked, same inode", !stat("linked", &st) && st.st_ino == held.st_ino); unlink("linked");
    out("link to it", link("other", p)); out("symlink to it", symlink("x", p)); out("mkdir", mkdir(p, 0700)); out("mknod", mknod(p, S_IFREG | 0600, 0)); out("unlink", unlink(p)); out("rmdir", rmdir(p)); out("rename from", rename(p, "renamed")); out("rename to", rename("other", p));
    char at[200]; snprintf(at, 200, "%s", p);
    out("chdir", chdir(p)); chdir(top);
    int in = inotify_init(); r = inotify_add_watch(in, p, IN_OPEN); out("inotify_add_watch", r < 0 ? r : 0); r = inotify_add_watch(in, p, IN_OPEN | IN_DONT_FOLLOW); out("inotify DONT_FOLLOW", r < 0 ? r : 0); r = inotify_add_watch(in, p, IN_OPEN | IN_ONLYDIR); out("inotify ONLYDIR", r < 0 ? r : 0); close(in);
    struct { struct file_handle h; char b[128]; } fh = { .h.handle_bytes = 128 }; int mnt; r = name_to_handle_at(AT_FDCWD, p, &fh.h, &mnt, AT_SYMLINK_FOLLOW); out("name_to_handle_at FOLLOW", r < 0 ? r : 0);
    f = syscall(428, AT_FDCWD, p, 0); out("open_tree", f < 0 ? f : 0); if (f >= 0) close(f);
}
static char names[16][200]; static int at_;
static const char *nm(const char *f, long a, long b) { char *n = names[at_++ % 16]; snprintf(n, 200, f, a, b); return n; }
static pid_t other, hidden; // holds the same descriptors
static void all(const char *o, int fd) {
    int root = !getuid(); object = o; fd_ = fd;
    struct { const char *w, *p; } ways[] = {
        { "self", nm("/proc/self/fd/%ld", fd, 0) }, { "pid", nm("/proc/%ld/fd/%ld", getpid(), fd) }, { "dev", nm("/dev/fd/%ld", fd, 0) },
        { "thread-self", nm("/proc/thread-self/fd/%ld", fd, 0) }, { "task", nm("/proc/self/task/%ld/fd/%ld", getpid(), fd) }, { "other", nm("/proc/%ld/fd/%ld", other, fd) },
        { "hidden", nm("/proc/%ld/fd/%ld", hidden, fd) }, { "symlink", "to-link" }, { "symlink to other", "to-other" } };
    unlink("to-link"); unlink("to-other"); need(symlink(ways[0].p, "to-link"), "symlink"); need(symlink(ways[5].p, "to-other"), "symlink");
    for (unsigned i = 0; i < sizeof ways / sizeof *ways; i++) { struct stat st; if (lstat("to-link", &st)) symlink(ways[0].p, "to-link"); if (lstat("to-other", &st)) symlink(ways[5].p, "to-other"); if (lstat("other", &st)) close(open("other", O_CREAT | O_RDWR, 0600)); if (lstat("renamed", &st) == 0) unlink("renamed"); way = ways[i].w; calls(ways[i].p, root); }
}
int main(void) { alarm(100);
    setvbuf(stdout, 0, _IOFBF, 1 << 16); umask(0);
    need(mkdtemp(top) ? 0 : -1, "mkdtemp"); need(chdir(top), "chdir");
    int file = open("file", O_CREAT | O_RDWR, 0644), gone = open("gone", O_CREAT | O_RDWR, 0644), path = open("file", O_PATH); need(mkdir("dir", 0755), "mkdir"); int dir = open("dir", O_RDONLY), mem = memfd_create("m", 0), p[2]; need(pipe(p), "pipe"); need(mkfifo("fifo", 0600), "mkfifo"); int fifo = open("fifo", O_PATH); need(symlink("file", "sl"), "symlink"); int sl = open("sl", O_PATH | O_NOFOLLOW); need(sl, "sl"); int sock = socket(AF_UNIX, SOCK_STREAM, 0), null = open("/dev/null", O_RDWR), closed = 90;
    unlink("gone"); close(open("other", O_CREAT | O_RDWR, 0600));
    int status = open("/proc/self/status", O_RDONLY); need(status, "status");
    other = fork(); if (!other) { pause(); _exit(0); }
    int told[2]; need(pipe(told), "pipe"); hidden = fork(); if (!hidden) { prctl(PR_SET_DUMPABLE, 0); write(told[1], "x", 1); pause(); _exit(0); } char x; read(told[0], &x, 1);
    all("file", file); all("O_PATH file", path); all("directory", dir); all("removed file", gone); all("memfd", mem); all("pipe", p[1]); all("fifo", fifo); all("link itself", sl); all("socket", sock); all("/dev/null", null); all("/proc file", status); all("closed", closed);
    kill(hidden, 9); waitpid(hidden, 0, 0); kill(other, 9); waitpid(other, 0, 0); way = "ended process"; object = "file"; struct stat st; out("stat", stat(nm("/proc/%ld/fd/%ld", other, file), &st));
    fflush(stdout); return 0;
}
