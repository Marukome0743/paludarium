/* The POSIX message queues' file system mounted away from /dev/mqueue: every
   mount shows the one file system of the mounter's IPC namespace, which has
   the calls on names there, a bind mount of one queue, and what is left of it
   once the namespace ended. Needs CAP_SYS_ADMIN. Each result is 0 or the
   errno. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

enum { MQ_OPEN = 240, MQ_UNLINK = 241, MQ_SEND = 242, MQ_RECEIVE = 243, FSOPEN = 430, FSCONFIG = 431, FSMOUNT = 432, MOVE_MOUNT = 429 };

static int failed(long r) { return r < 0 ? errno : 0; }
static void result(const char *label, long r) { printf("%s=%d\n", label, failed(r)); }
static long queue(const char *name, int flags) { return syscall(MQ_OPEN, name, flags, 0644, NULL); }
static long mq(const char *place, unsigned long flags, const char *options) {
    return mount("none", place, "mqueue", flags, options);
}
static void show(const char *path) {
    struct stat st = {0};
    int error = failed(lstat(path, &st));
    printf("  %s: errno=%d mode=%o links=%d size=%ld uid=%d\n", path, error, (unsigned)st.st_mode, (int)st.st_nlink,
           (long)st.st_size, (int)st.st_uid);
}
static void held(const char *label, int fd, const char *mount_) {
    char link[64], name[256];
    struct stat st = {0}, there = {0};
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, name, sizeof name - 1);
    name[n < 0 ? 0 : n] = 0;
    fstat(fd, &st);
    stat(mount_, &there);
    printf("  %s: name=%s links=%d same device=%d\n", label, name, (int)st.st_nlink, st.st_dev == there.st_dev);
}
static int entries(const char *path) {
    char buf[4096];
    int n = 0, fd = open(path, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return -errno;
    for (long got; (got = syscall(SYS_getdents64, fd, buf, sizeof buf)) > 0;)
        for (long at = 0; at < got; at += *(unsigned short *)(buf + at + 16)) n++;
    close(fd);
    return n;
}
static void count(const char *path) { printf("  %s: entries=%d\n", path, entries(path)); }
static void mounts(const char *base) {
    char line[4096], root[1024], place[1024], options[1024];
    FILE *f = fopen("/proc/self/mountinfo", "r");
    while (f && fgets(line, sizeof line, f)) {
        char *dash = strstr(line, " - ");
        if (sscanf(line, "%*s %*s %*s %1023s %1023s %1023s", root, place, options) == 3 && dash &&
            !strncmp(place, base, strlen(base)))
            printf("  %s root=%s %s%s", place, root, options, dash);
    }
    if (f) fclose(f);
}
static void contents(int queue_, int file) {
    static char message[8192];
    char buf[128] = "";
    unsigned priority;
    result("send", syscall(MQ_SEND, queue_, "hello", 5, 0, NULL));
    long n = read(file, buf, sizeof buf - 1);
    printf("read=%ld %s", n, n > 0 ? buf : "\n");
    n = syscall(MQ_RECEIVE, file, message, sizeof message, &priority, NULL);
    printf("receive=%ld\n", n);
}
static void names(void) {
    struct stat st;
    struct statfs fs = {0};
    result("creat", open("q/two", O_CREAT | O_EXCL | O_RDWR, 0600));
    show("q/two");
    result("creat again", open("q/two", O_CREAT | O_EXCL | O_RDWR, 0600));
    result("by its queue name", queue("two", O_RDWR));
    result("second mount", mq("q2", 0, NULL));
    count("q");
    count("q2");
    show("q2");
    result("mkdir", mkdir("q/dir", 0755));
    result("symlink", symlink("x", "q/link"));
    result("fifo", mknod("q/fifo", S_IFIFO | 0644, 0));
    result("regular", mknod("q/three", S_IFREG | 0644, 0));
    result("link", link("q/one", "q/hard"));
    result("link there", link("q/one", "q/two"));
    result("link across", link("q/one", "q2/hard"));
    result("link out", link("q/one", "hard"));
    result("link in", link("file", "q/hard"));
    result("rename", rename("q/one", "q/uno"));
    result("rename itself", rename("q/one", "q/one"));
    result("rename across", rename("q/one", "q2/one"));
    result("rename out", rename("q/one", "uno"));
    result("rename in", rename("file", "q/file"));
    result("chmod", chmod("q/two", 0640));
    show("q2/two");
    result("truncate", truncate("q/two", 0));
    show("q2/two");
    result("access", access("q2/two", R_OK | W_OK));
    result("rmdir", rmdir("q/two"));
    result("unlink", unlink("q2/two"));
    result("unlink again", syscall(MQ_UNLINK, "two"));
    result("stat", stat("q/two", &st));
    result("statfs", statfs("q/one", &fs));
    printf("type=%lx namelen=%ld bsize=%ld\n", (long)fs.f_type, (long)fs.f_namelen, (long)fs.f_bsize);
    result("chmod root", chmod("q", 01755));
    show("q2");
    result("chmod root back", chmod("q2", 01777));
}
static void through_links(void) {
    result("symlink to it", symlink("q", "link"));
    result("open", open("link/one", O_RDWR));
    int four = open("link/four", O_CREAT | O_RDWR, 0600);
    result("creat", four);
    result("found", queue("four", O_RDWR));
    count("link");
    result("unlink", unlink("link/four"));
    result("found", queue("four", O_RDWR));
    int dir = open("link", O_RDONLY | O_DIRECTORY);
    result("openat", openat(dir, "one", O_RDONLY));
    result("unlinkat", unlinkat(dir, "none", 0));
    close(dir);
    result("chdir", chdir("q"));
    result("open", open("one", O_RDWR));
    result("up", chdir(".."));
}
static void read_only(void) {
    result("read-only mount", mq("ro", MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, ""));
    result("creat", open("ro/five", O_CREAT | O_RDWR, 0600));
    result("open for reading", open("ro/one", O_RDONLY));
    result("open for writing", open("ro/one", O_RDWR));
    result("creat there", open("ro/one", O_CREAT | O_RDONLY, 0600));
    result("mknod", mknod("ro/five", S_IFREG | 0644, 0));
    result("mknod there", mknod("ro/one", S_IFREG | 0644, 0));
    result("unlink", unlink("ro/one"));
    result("unlink none", unlink("ro/none"));
    result("rename", rename("ro/one", "ro/uno"));
    result("chmod", chmod("ro/one", 0600));
    result("queue", queue("five", O_CREAT | O_RDWR));
    result("still in use", umount("ro"));
    result("detach", umount2("ro", MNT_DETACH));
}
/* A mount of one queue's file, which outlives its name. */
static void bound(const char *base) {
    result("bind", mount("q/one", "target", NULL, MS_BIND, NULL));
    mounts(base);
    int fd = open("target", O_RDWR);
    result("open", fd);
    held("bound", fd, "q");
    result("busy", unlink("target"));
    result("unlink", unlink("q/one"));
    held("bound", fd, "q");
    mounts(base);
    show("target");
    result("open", open("target", O_RDWR));
    result("a new one", queue("one", O_CREAT | O_EXCL | O_RDWR));
    result("chmod", chmod("target", 0600));
    show("target");
    show("q/one");
    result("in use", umount("target"));
    close(fd);
    result("detach", umount2("target", MNT_DETACH));
}
static void context(void) {
    int fd = syscall(FSOPEN, "mqueue", 0);
    result("fsopen", fd);
    result("option", syscall(FSCONFIG, fd, 1, "size", "1", 0));
    result("source", syscall(FSCONFIG, fd, 1, "source", "queues", 0));
    result("create", syscall(FSCONFIG, fd, 6, NULL, NULL, 0));
    int tree = syscall(FSMOUNT, fd, 0, 0);
    result("fsmount", tree);
    result("in the tree", openat(tree, "one", O_RDWR));
    result("move", syscall(MOVE_MOUNT, tree, "", AT_FDCWD, "ro", 4));
    count("ro");
}
static void in_child(void (*what)(void)) {
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) {
        what();
        fflush(stdout);
        _exit(0);
    }
    waitpid(pid, NULL, 0);
}
static void another(void) {
    struct stat first, other;
    result("unshare", unshare(CLONE_NEWIPC));
    count("q");
    result("not here", queue("one", O_RDWR));
    result("mount", mq("other", 0, NULL));
    result("own", queue("own", O_CREAT | O_RDWR));
    count("q");
    count("other");
    held("own", queue("own", O_RDWR), "other");
    stat("q", &first);
    stat("other", &other);
    printf("another device=%d\n", first.st_dev != other.st_dev);
    int fd = open("q/six", O_CREAT | O_RDWR, 0600);
    result("creat in the first", fd);
    result("rename between", rename("q/six", "other/six"));
    result("own six", queue("six", O_RDWR));
}
static void nobody(void) {
    syscall(SYS_setuid, 65534);
    result("mount", mq("/dev/mqueue", 0, NULL));
    result("unshare user mnt", unshare(CLONE_NEWUSER | CLONE_NEWNS));
    result("mount", mq("/dev/mqueue", 0, NULL));
    result("unshare ipc", unshare(CLONE_NEWIPC));
    result("mount", mq("/dev/mqueue", 0, NULL));
    count("/dev/mqueue");
}
int main(void) {
    static char base[] = "/tmp/mqueue-mounts-XXXXXX";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (unshare(CLONE_NEWNS | CLONE_NEWIPC) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) || !mkdtemp(base) ||
        chmod(base, 0755) || mount("none", base, "tmpfs", 0, "mode=755") || chdir(base)) {
        printf("setup: %d\n", errno);
        return 1;
    }
    /* This namespace's over the first one's. */
    int over = queue("over", O_CREAT | O_RDWR);
    result("over", over);
    result("on /dev/mqueue", mq("/dev/mqueue", 0, NULL));
    count("/dev/mqueue");
    held("over", over, "/dev/mqueue");
    result("open", open("/dev/mqueue/over", O_RDWR));
    result("unlink", unlink("/dev/mqueue/over"));
    result("not there", queue("over", O_RDWR));
    result("busy", umount("/dev/mqueue"));
    result("detach", umount2("/dev/mqueue", MNT_DETACH));
    result("not in the first", open("/dev/mqueue/over", O_RDWR));
    in_child(nobody);
    /* One name in every run, for the paths printed. */
    if (mkdir("w", 0755) || chroot(".") || chdir("/w")) return 1;
    mkdir("q", 0755), mkdir("q2", 0755), mkdir("ro", 0755), mkdir("other", 0755), mkdir("/proc", 0755);
    close(open("target", O_CREAT | O_RDWR, 0644));
    close(open("file", O_CREAT | O_RDWR, 0644));
    if (mount("proc", "/proc", "proc", 0, NULL)) return 1;

    result("option", mq("q", 0, "size=1"));
    result("on a file", mq("file", 0, NULL));
    result("mount", mq("q", 0, NULL));
    show("q");
    int one = queue("one", O_CREAT | O_RDWR);
    result("one", one);
    held("one", one, "q");
    show("q");
    show("q/one");
    int file = open("q/one", O_RDWR);
    result("open", file);
    held("opened", file, "q");
    contents(one, file);
    names();
    through_links();
    read_only();
    result("busy", umount("q"));
    bound("/w/target");
    context();
    mounts("/w/");
    in_child(another);
    /* The other namespace ended. */
    count("other");
    result("open", open("other/own", O_RDWR));
    result("creat", open("other/new", O_CREAT | O_RDWR, 0600));
    result("unlink", unlink("other/own"));
    count("other");
    result("in use", umount("other"));
    result("made read-only", mount(NULL, "other", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL));
    result("remounted", mount(NULL, "other", NULL, MS_REMOUNT | MS_RDONLY, NULL));
    result("detach", umount2("q", MNT_DETACH));
    show("q");
    result("still there", queue("one", O_RDWR));
    count("q2");
    return 0;
}
