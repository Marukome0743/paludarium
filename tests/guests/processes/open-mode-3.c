/* What a file opened with the access mode 3 may do: Linux asks for reading
 * and writing at the open and then allows neither, but for ioctl and what
 * else asks for no access. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

static int err(long result) { return result < 0 ? errno : 0; }

static void row(const char *name, const char *path, int flags) {
    int fd = open(path, 3 | flags);
    printf("%s: opened %d", name, err(fd));
    if (fd < 0) {
        printf("\n");
        return;
    }
    char b[8] = "abcdefg";
    struct iovec v = {b, 4};
    struct stat st;
    int pipes[2], other = memfd_create("other", 0);
    if (pipe2(pipes, O_NONBLOCK) || write(pipes[1], "xyz", 3) != 3 || write(other, "xyz", 3) != 3) exit(1);
    printf(", flags %o", fcntl(fd, F_GETFL) & (O_ACCMODE | O_APPEND | O_PATH));
    printf(", read %d %d %d %d", err(read(fd, b, 4)), err(read(fd, b, 0)), err(pread(fd, b, 4, 0)), err(readv(fd, &v, 1)));
    printf(", write %d %d %d %d", err(write(fd, b, 4)), err(write(fd, b, 0)), err(pwrite(fd, b, 4, 0)),
           err(writev(fd, &v, 1)));
    printf(", seek %d, stat %d", err(lseek(fd, 0, SEEK_SET)), err(fstat(fd, &st)));
    printf(", truncate %d, allocate %d, sync %d", err(ftruncate(fd, 2)), err(fallocate(fd, 0, 0, 8)), err(fsync(fd)));
    printf(", advise %d, ahead %d", posix_fadvise(fd, 0, 0, POSIX_FADV_NORMAL), err(readahead(fd, 0, 4)));
    static const int prots[] = {PROT_NONE, PROT_READ, PROT_WRITE};
    printf(", map");
    for (int i = 0; i < 6; i++) {
        void *m = mmap(NULL, 4096, prots[i % 3], i < 3 ? MAP_SHARED : MAP_PRIVATE, fd, 0);
        printf(" %d", m == MAP_FAILED ? errno : 0);
    }
    printf(", send %d %d", err(sendfile(pipes[1], fd, NULL, 2)), err(sendfile(fd, other, &(off_t){0}, 2)));
    printf(", splice %d %d", err(splice(fd, NULL, pipes[1], NULL, 2, SPLICE_F_NONBLOCK)),
           err(splice(pipes[0], NULL, fd, NULL, 2, SPLICE_F_NONBLOCK)));
    printf(", copy %d %d", err(copy_file_range(fd, &(off_t){0}, other, &(off_t){0}, 2, 0)),
           err(copy_file_range(other, &(off_t){0}, fd, &(off_t){0}, 2, 0)));
    printf(", flock %d %d", err(flock(fd, LOCK_SH | LOCK_NB)), err(flock(fd, LOCK_EX | LOCK_NB)));
    flock(fd, LOCK_UN);
    struct flock l = {.l_type = F_RDLCK, .l_len = 1};
    int shared = err(fcntl(fd, F_SETLK, &l));
    l.l_type = F_WRLCK;
    printf(", lock %d %d", shared, err(fcntl(fd, F_SETLK, &l)));
    printf(", lease %d %d", err(fcntl(fd, F_SETLEASE, F_RDLCK)), err(fcntl(fd, F_SETLEASE, F_WRLCK)));
    fcntl(fd, F_SETLEASE, F_UNLCK);
    int n = 0;
    printf(", FIONREAD %d, FIONBIO %d", err(ioctl(fd, FIONREAD, &n)), err(ioctl(fd, FIONBIO, &n)));
    struct pollfd p = {fd, POLLIN | POLLOUT, 0};
    poll(&p, 1, 0);
    printf(", poll %x, mode %d, times %d", p.revents, err(fchmod(fd, st.st_mode & 07777)), err(futimens(fd, NULL)));
    char link[40];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    struct stat at;
    printf(", link %o", lstat(link, &at) ? 0 : at.st_mode & 0777);
    static const int again[] = {O_RDONLY, O_WRONLY, 3};
    printf(", again");
    for (int i = 0; i < 3; i++) {
        int f = open(link, again[i] | O_NONBLOCK);
        printf(" %d", err(f));
        if (f >= 0) close(f);
    }
    printf("\n");
    close(fd), close(other), close(pipes[0]), close(pipes[1]);
}

/* Runs f in a child, which may change what it is. */
static void apart(void (*f)(void)) {
    fflush(stdout);
    int status;
    pid_t pid = fork();
    if (!pid) {
        alarm(20);
        f();
        fflush(stdout);
        _exit(0);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid || status) printf("the child ended with %x\n", status);
}

static void modes(void) {
    static const int modes[] = {0, 0400, 0200, 0600};
    for (int i = 0; i < 4; i++) {
        char name[32];
        snprintf(name, sizeof name, "m%o", modes[i]);
        close(open(name, O_CREAT | O_WRONLY, 0600));
        if (chmod(name, modes[i]) || chown(name, 65534, 65534)) exit(1);
    }
    if (setresgid(65534, 65534, 65534) || setresuid(65534, 65534, 65534)) exit(1);
    for (int i = 0; i < 4; i++) {
        char name[32];
        snprintf(name, sizeof name, "m%o", modes[i]);
        int fd = open(name, 3);
        printf("mode %o as nobody: %d\n", modes[i], err(fd));
    }
    printf("/proc/version as nobody: %d, /proc/sys/kernel/ostype: %d, /dev/null: %d\n", err(open("/proc/version", 3)),
           err(open("/proc/sys/kernel/ostype", 3)), err(open("/dev/null", 3)));
}

static void fifo(void) {
    if (mkfifo("p", 0600)) exit(1);
    printf("a fifo alone, nonblock: %d\n", err(open("p", 3 | O_NONBLOCK)));
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) {
        alarm(1);
        _exit(open("p", 3) < 0 ? errno : 100);
    }
    int status;
    waitpid(pid, &status, 0);
    printf("a fifo alone, blocking: ended %x\n", status);
    int both = open("p", O_RDWR);
    printf("a fifo with both ends: %d\n", err(both));
    row("a fifo with both ends", "p", O_NONBLOCK);
}

static void mounts(void) {
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) || mkdir("ro", 0755) ||
        mount("t", "ro", "tmpfs", 0, NULL))
        exit(1);
    close(open("ro/f", O_CREAT | O_WRONLY, 0755));
    int fd = open("ro/f", 3);
    printf("read-only while it is open: %d", err(mount(NULL, "ro", NULL, MS_REMOUNT | MS_RDONLY, NULL)));
    close(fd);
    printf(", closed: %d", err(mount(NULL, "ro", NULL, MS_REMOUNT | MS_RDONLY, NULL)));
    printf(", then opened %d, with O_CREAT %d, new %d\n", err(open("ro/f", 3)), err(open("ro/f", 3 | O_CREAT, 0600)),
           err(open("ro/n", 3 | O_CREAT, 0600)));
}

static void others(void) {
    int fd = open("new", 3 | O_CREAT | O_EXCL, 0400);
    printf("made: %d", err(fd));
    close(fd);
    fd = open("f", O_WRONLY);
    if (write(fd, "12345", 5) != 5) exit(1);
    close(fd);
    struct stat st;
    fd = open("f", 3 | O_TRUNC);
    stat("f", &st);
    printf(", emptied: %d, size %ld", err(fd), (long)st.st_size);
    close(fd);
    printf(", unnamed: %d", err(open(".", 3 | O_TMPFILE, 0600)));
    printf(", O_DIRECTORY: %d, O_PATH: %o\n", err(open(".", 3 | O_DIRECTORY)), fcntl(open("f", 3 | O_PATH), F_GETFL) & 3);
    struct {
        unsigned long flags, mode, resolve;
    } how = {3, 0, 0};
    printf("openat2: %d", err(syscall(SYS_openat2, AT_FDCWD, "f", &how, sizeof how)));
    int in = inotify_init1(IN_NONBLOCK);
    inotify_add_watch(in, "f", IN_ALL_EVENTS);
    close(open("f", 3));
    char buffer[512];
    ssize_t n = read(in, buffer, sizeof buffer);
    printf(", events");
    for (ssize_t i = 0; i < n; i += 16 + ((struct inotify_event *)(buffer + i))->len)
        printf(" %x", ((struct inotify_event *)(buffer + i))->mask);
    fd = open("f", 3);
    int reader = open("f", O_RDONLY);
    printf(", a read lease beside it: %d", err(fcntl(reader, F_SETLEASE, F_RDLCK)));
    fcntl(reader, F_SETLEASE, F_UNLCK);
    chmod("f", 0755);
    execl("f", "f", (char *)NULL);
    printf(", run beside it: %d\n", errno);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    char dir[] = "/tmp/open-mode-3-XXXXXX";
    if (!mkdtemp(dir) || chdir(dir) || mount("t", dir, "tmpfs", 0, NULL) || chdir(dir) || chmod(".", 0755)) return 1;
    close(open("f", O_CREAT | O_WRONLY, 0600));
    row("a file", "f", 0);
    row("a file, appending", "f", O_APPEND);
    row("a folder", ".", 0);
    static const char *const paths[] = {
        "/dev/null", "/dev/zero", "/dev/full", "/dev/urandom", "/dev/ptmx", "/dev/tty", "/proc/version", "/proc/self/status",
        "/proc/self/comm", "/proc/self/mem", "/proc/self/maps", "/proc/self/oom_score_adj", "/proc/sys/kernel/ostype",
        "/proc/sys/kernel/domainname", "/proc/self/ns/uts", "/sys/devices/system/cpu/online", "/sys/kernel/mm/transparent_hugepage/enabled"};
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) row(paths[i], paths[i], O_NONBLOCK);
    apart(modes);
    apart(fifo);
    apart(mounts);
    apart(others);
    chdir("/");
    umount2(dir, MNT_DETACH);
    rmdir(dir);
    return 0;
}
