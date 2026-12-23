/* open_by_handle_at where names mislead: a mount over the anchor or over the
 * file's old name, a hidden hard link, an open that is refused, a FIFO, a
 * lowered fs.nr_open, a thread group whose leader is gone and Landlock. */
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
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

struct handle {
    unsigned bytes;
    int type;
    unsigned char id[128];
};
static struct handle handle_of(int at, const char *path) {
    struct handle h = {.bytes = 128};
    int mount;
    if (syscall(SYS_name_to_handle_at, at, path, &h, &mount, *path ? 0 : AT_EMPTY_PATH)) {
        printf("no handle of %s: %d\n", path, errno);
    }
    return h;
}
static int by(int mount, struct handle *h, int flags) {
    long fd = syscall(SYS_open_by_handle_at, mount, h, flags);
    return fd < 0 ? -errno : (int)fd;
}
static int through(int fd, int flags) {
    char link[40];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    int opened = open(link, flags);
    return opened < 0 ? -errno : opened;
}
static int make(const char *name, const char *text) {
    int fd = open(name, O_RDWR | O_CREAT | O_EXCL, 0644);
    if (fd < 0 || write(fd, text, strlen(text)) < 0) printf("cannot make %s: %d\n", name, errno);
    return fd;
}
static void tmpfs(const char *at) {
    if (mount("t", at, "tmpfs", 0, NULL)) printf("cannot mount %s: %d\n", at, errno);
}
/* What was opened, which is closed. */
static void tell(const char *what, int fd) {
    if (fd < 0) {
        printf("%s: error %d\n", what, -fd);
    } else {
        struct stat s;
        fstat(fd, &s);
        char text[32] = "";
        ssize_t n = pread(fd, text, sizeof text - 1, 0);
        text[n < 0 ? 0 : n] = 0;
        int flags = fcntl(fd, F_GETFL);
        printf("%s: \"%s\" links %d flags %o\n", what, text, (int)s.st_nlink, flags);
        close(fd);
    }
    fflush(stdout);
}

static void covered(void) {
    mkdir("m", 0755);
    tmpfs("m");
    int kept = make("m/a", "lower"), below = open("m", O_RDONLY | O_DIRECTORY);
    struct handle a = handle_of(below, "a"), itself = handle_of(below, "");
    tmpfs("m");
    int over = make("m/a", "upper");
    struct stat one, other;
    fstat(kept, &one);
    fstat(over, &other);
    printf("the same number twice: %d\n", one.st_ino == other.st_ino);
    tell("on a covered mount", by(below, &a, O_RDONLY));
    int root = by(below, &itself, O_RDONLY | O_DIRECTORY);
    printf("a covered root: %d\n", root < 0 ? root : 0);
    close(root);
    close(over);
    umount("m");
    unlink("m/a");
    tell("uncovered and removed", by(below, &a, O_RDONLY));
    umount2("m", MNT_DETACH);
    close(make("m/a", "under"));
    tell("on a detached mount", by(below, &a, O_RDONLY));
    close(kept);
    tell("held by nothing", by(below, &a, O_RDONLY));
    unlink("m/a");
}
static void replaced(void) {
    mkdir("n", 0755);
    tmpfs("n");
    int kept = make("n/x", "kept"), root = open("n", O_RDONLY | O_DIRECTORY);
    struct handle x = handle_of(root, "x");
    unlink("n/x");
    tmpfs("n");
    int over = make("n/x", "replacement");
    tell("another mount's file at its name", by(root, &x, O_RDONLY));
    tell("by its link", through(kept, O_RDONLY));
    close(over);
    umount("n");
    close(kept);
    umount2("n", MNT_DETACH);
}
static void hidden_link(int root) {
    mkdir("a", 0755);
    mkdir("b", 0755);
    close(make("a/h", "linked"));
    if (link("a/h", "b/h")) printf("cannot link: %d\n", errno);
    struct handle h = handle_of(root, "b/h");
    tmpfs("a");
    tell("a hard link hidden", by(root, &h, O_RDONLY));
    tmpfs("b");
    umount("b");
    umount("a");
}
static void refused(int root) {
    close(make("f", "content"));
    int kept = open("f", O_RDONLY);
    struct handle h = handle_of(root, "f");
    unlink("f");
    static const struct {
        const char *name;
        int flags;
    } opens[] = {
        {"read, truncate", O_RDONLY | O_TRUNC},
        {"write", O_WRONLY},
        {"write, truncate", O_WRONLY | O_TRUNC},
        {"path, truncate", O_PATH | O_TRUNC},
    };
    for (int writable = 0; writable < 2; writable++) {
        int done = mount(NULL, ".", NULL, MS_REMOUNT | MS_BIND | (writable ? 0 : MS_RDONLY), NULL);
        printf("%s: %d\n", writable ? "writable" : "read-only", done ? errno : 0);
        for (size_t i = 0; i < sizeof opens / sizeof *opens; i++) {
            struct stat s;
            int fd = by(root, &h, opens[i].flags);
            fstat(kept, &s);
            printf("%s by handle %d, %d bytes left", opens[i].name, fd < 0 ? fd : 0, (int)s.st_size);
            if (fd >= 0) close(fd);
            fd = through(kept, opens[i].flags);
            fstat(kept, &s);
            printf("; by link %d, %d\n", fd < 0 ? fd : 0, (int)s.st_size);
            if (fd >= 0) close(fd);
        }
    }
    close(kept);
}
static void mapped(int root) {
    int fd = make("map", "mapped");
    struct handle h = handle_of(root, "map");
    unlink("map");
    void *at = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    tell("mapped after its removal", by(root, &h, O_RDONLY));
    munmap(at, 4096);
    tell("then unmapped", by(root, &h, O_RDONLY));
}
static void fifo(int root) {
    signal(SIGPIPE, SIG_IGN);
    mkfifo("fifo", 0600);
    int path = open("fifo", O_PATH);
    struct handle h = handle_of(root, "fifo");
    unlink("fifo");
    int alone = by(root, &h, O_WRONLY | O_NONBLOCK), reader = by(root, &h, O_RDONLY | O_NONBLOCK);
    int again = by(root, &h, O_PATH), writer = by(root, &h, O_WRONLY | O_NONBLOCK);
    char text[4] = "";
    int wrote = (int)write(writer, "ab", 2), got = (int)read(reader, text, 3);
    printf("a FIFO its path holds: writer %d, then wrote %d got %d\n", alone, wrote, got);
    int reads = fcntl(reader, F_GETFL), names = fcntl(again, F_GETFL);
    printf("flags %o and %o\n", reads, names);
    close(reader);
    int broken = write(writer, "a", 1) < 0 ? errno : 0;
    close(writer);
    close(again);
    close(path);
    printf("without a reader %d, closed %d\n", broken, by(root, &h, O_PATH));
    mkfifo("fifo", 0600);
    int both = open("fifo", O_RDWR);
    h = handle_of(root, "fifo");
    unlink("fifo");
    again = by(root, &h, O_PATH);
    close(both);
    reader = by(root, &h, O_RDONLY | O_NONBLOCK);
    printf("held by a handle's path: %d", reader < 0 ? reader : 0);
    close(reader);
    close(again);
    printf(", closed %d\n", by(root, &h, O_PATH));
}
static void slots(int root) {
    int fd = make("slots", "slots");
    struct handle h = handle_of(root, "slots");
    unlink("slots");
    struct rlimit files = {70000, 70000};
    setrlimit(RLIMIT_NOFILE, &files);
    dup2(fd, 5000);
    int limit = open("/proc/sys/fs/nr_open", O_RDWR);
    char was[32] = "";
    ssize_t n = read(limit, was, sizeof was - 1);
    if (n < 0 || pwrite(limit, "1024", 4, 0) < 0) printf("cannot lower nr_open: %d\n", errno);
    tell("fs.nr_open lowered", by(root, &h, O_RDONLY));
    if (n > 0 && pwrite(limit, was, (size_t)n, 0) < 0) printf("cannot restore nr_open: %d\n", errno);
}

static int leaderless_root;
static struct handle leaderless_handle;
static void *without_leader(void *unused) {
    (void)unused;
    /* Until the leader is a zombie, as its stat file tells. */
    for (int i = 0; i < 500; i++) {
        char text[256] = "";
        int fd = open("/proc/self/stat", O_RDONLY);
        ssize_t n = read(fd, text, sizeof text - 1);
        close(fd);
        char *state = n > 0 ? strrchr(text, ')') : NULL;
        if (state && state[2] == 'Z') break;
        usleep(10000);
    }
    tell("the leader gone", by(leaderless_root, &leaderless_handle, O_RDONLY));
    exit(0);
}
static void leader(int root) {
    if (make("lead", "leader") < 0) return;
    leaderless_root = root;
    leaderless_handle = handle_of(root, "lead");
    unlink("lead");
    pthread_t thread;
    pthread_create(&thread, NULL, without_leader, NULL);
    pthread_exit(NULL);
}
static void landlock(int root) {
    int below = make("ruled/file", "ruled"), beside = make("beside", "beside");
    struct handle a = handle_of(root, "ruled/file"), b = handle_of(root, "beside");
    unsigned long long read_file = 1 << 2;
    int rules = (int)syscall(SYS_landlock_create_ruleset, &read_file, sizeof read_file, 0);
    struct __attribute__((packed)) {
        unsigned long long access;
        int parent;
    } rule = {read_file, open("ruled", O_PATH)};
    if (syscall(SYS_landlock_add_rule, rules, 1, &rule, 0)) printf("no rule: %d\n", errno);
    unlink("ruled/file");
    unlink("beside");
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    if (syscall(SYS_landlock_restrict_self, rules, 0)) printf("not restricted: %d\n", errno);
    tell("removed below a rule", by(root, &a, O_RDONLY));
    tell("removed beside it", by(root, &b, O_RDONLY));
    close(below);
    close(beside);
}
static void child(void (*run)(int), int root) {
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) {
        run(root);
        fflush(stdout);
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (status) printf("a child's status: %x\n", status);
}

int main(void) {
    char dir[] = "/tmp/handle-mounts-XXXXXX";
    alarm(60);
    umask(0);
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) {
        printf("no mount namespace: %d\n", errno);
        return 1;
    }
    if (!mkdtemp(dir)) return 1;
    tmpfs(dir);
    if (chdir(dir)) return 1;
    int root = open(".", O_RDONLY | O_DIRECTORY);
    mkdir("ruled", 0755);
    covered();
    replaced();
    hidden_link(root);
    refused(root);
    mapped(root);
    fifo(root);
    child(slots, root);
    child(leader, root);
    child(landlock, root);
    close(root);
    if (chdir("/") || umount2(dir, MNT_DETACH) || rmdir(dir)) printf("left something: %d\n", errno);
    return 0;
}
