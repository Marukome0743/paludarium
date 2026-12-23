/* Root renaming, swapping, linking and removing the kernel's own nodes and
   links in /dev. devtmpfs is one file system for the whole machine, so this
   works on new names (hard links) of nodes, which other programs do not see,
   and gives /dev/full its own name back at once. Needs CAP_SYS_ADMIN. Each
   result is 0 or the errno. */
#define _GNU_SOURCE
#include <dirent.h>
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

#define A "/dev/names-a"
#define B "/dev/names-b"
#define C "/dev/names-c"
#define DIR1 "/dev/names-dir"
#define DIR2 "/dev/names-moved"

static int failed(long r) { return r < 0 ? errno : 0; }
/* The device a name is, by its minor number of major 1. */
static void show(const char *path) {
    struct stat st = {0}, full, zero;
    int error = failed(lstat(path, &st));
    stat("/dev/full", &full);
    stat("/dev/zero", &zero);
    printf("  %s: errno=%d type=%o rdev=%lx links=%d%s%s\n", path, error, (unsigned)st.st_mode >> 12,
           (unsigned long)st.st_rdev, error ? 0 : (int)st.st_nlink,
           !error && st.st_ino == full.st_ino && st.st_dev == full.st_dev ? " full" : "",
           !error && st.st_ino == zero.st_ino && st.st_dev == zero.st_dev ? " zero" : "");
}
static void held(const char *label, int fd) {
    char link[64], name[256];
    struct stat st = {0};
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, name, sizeof name - 1);
    name[n < 0 ? 0 : n] = 0;
    fstat(fd, &st);
    printf("  %s: name=%s rdev=%lx links=%d", label, name, (unsigned long)st.st_rdev, (int)st.st_nlink);
    int written = failed(write(fd, "x", 1));
    printf(" write=%d", written);
    int again = open(link, O_WRONLY);
    int opened = failed(again);
    struct stat other = {0};
    if (again >= 0) {
        fstat(again, &other);
        close(again);
    }
    printf(" again=%d same=%d\n", opened, other.st_rdev == st.st_rdev);
}
/* The root of the mount at `place`, as mountinfo has it. */
static void mounted(const char *place) {
    char line[4096], root[1024], at[1024];
    FILE *f = fopen("/proc/self/mountinfo", "r");
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "%*s %*s %*s %1023s %1023s", root, at) == 2 && !strcmp(at, place))
            printf("  root=%s\n", root);
    if (f) fclose(f);
}
static void result(const char *label, long r) { printf("%s=%d\n", label, failed(r)); }
static long swap(const char *a, const char *b, unsigned flags) {
    return syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, flags);
}
/* A mount of a node alone, found at `from`, whose name in /dev is renamed and
   removed. */
static void bound(const char *from) {
    char file[] = "/tmp/names-file-XXXXXX";
    close(mkstemp(file));
    result("link", link("/dev/full", A));
    result("bind", mount(from, file, NULL, MS_BIND, NULL));
    mounted(file);
    result("rename", rename(A, B));
    mounted(file);
    result("unlink", unlink(B));
    mounted(file);
    struct stat st = {0};
    int found = failed(stat(file, &st));
    int bound_fd = open(file, O_WRONLY);
    int written = failed(write(bound_fd, "x", 1));
    printf("  the mount: stat=%d rdev=%lx links=%d write=%d\n", found, (unsigned long)st.st_rdev,
           (int)st.st_nlink, written);
    close(bound_fd);
    umount2(file, MNT_DETACH);
    unlink(file);
}
/* Whether /dev lists the name. */
static void listed(const char *name) {
    DIR *dir = opendir("/dev");
    int found = 0, type = 0;
    for (struct dirent *e; dir && (e = readdir(dir));)
        if (!strcmp(e->d_name, name)) {
            found++;
            type = e->d_type;
        }
    if (dir) closedir(dir);
    printf("  listed %s: %d type=%d\n", name, found, type);
}
static void removed(const char *path) { result(path, unlink(path)); }

int main(void) {
    static char base[] = "/tmp/dev-names-XXXXXX";
    char there_a[64], there_b[64];
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) || !mkdtemp(base)) {
        printf("setup: %d\n", errno);
        return 1;
    }
    result("link full", link("/dev/full", A));
    result("link zero", link("/dev/zero", C));
    result("link again", link("/dev/zero", C));
    show(A);
    listed("names-a");
    int full = open(A, O_WRONLY), zero = open(C, O_WRONLY);
    held("full", full);
    result("rename", rename(A, B));
    show(A);
    show(B);
    held("full", full);
    result("itself", rename(B, B));
    result("one inode", rename(B, "/dev/full"));
    show(B);

    result("noreplace", swap(B, C, RENAME_NOREPLACE));
    result("noreplace free", swap(B, A, RENAME_NOREPLACE));
    result("exchange missing", swap(A, B, RENAME_EXCHANGE));
    result("exchange", swap(A, C, RENAME_EXCHANGE));
    show(A);
    show(C);
    held("full", full);
    held("zero", zero);
    int file = open(B, O_WRONLY | O_CREAT | O_EXCL, 0644);
    write(file, "text", 4);
    close(file);
    result("exchange with a file", swap(C, B, RENAME_EXCHANGE));
    show(B);
    show(C);
    held("full", full);
    result("rename over a file", rename(B, C));
    show(C);
    result("rename over a node", rename(C, A));
    show(A);
    held("full", full);
    held("zero", zero);

    mkdir(DIR1, 0755);
    result("node over a directory", rename(A, DIR1));
    result("directory over a node", rename(DIR1, A));
    result("into a directory", rename(A, DIR1 "/in"));
    result("the directory", rename(DIR1, DIR2));
    show(DIR2 "/in");
    held("full", full);
    result("not empty", rmdir(DIR2));
    result("to another file system", rename(DIR2 "/in", "/tmp/dev-names-in"));
    result("link there", link(DIR2 "/in", "/tmp/dev-names-in"));
    result("as a directory", rmdir(DIR2 "/in"));
    result("with a slash", unlink(DIR2 "/in/"));

    result("link ptmx", link("/dev/ptmx", A));
    result("link ptmx away", link("/dev/ptmx", DIR2 "/ptmx"));
    int terminal = open(A, O_RDWR | O_NOCTTY);
    result("open ptmx", terminal);
    result("open ptmx away", open(DIR2 "/ptmx", O_RDWR | O_NOCTTY));
    removed(DIR2 "/ptmx");
    removed(A);
    char target[64] = "";
    result("link stdin", link("/dev/stdin", A));
    result("readlink", readlink(A, target, sizeof target - 1));
    printf("  target=%s\n", target);
    result("rename stdin", rename(A, B));
    result("open through it", open(B, O_PATH | O_NOFOLLOW));
    removed(B);
    show(B);

    bound(A);

    result("mount", mount("none", base, "devtmpfs", 0, NULL));
    snprintf(there_a, sizeof there_a, "%s/names-a", base);
    snprintf(there_b, sizeof there_b, "%s/names-b", base);
    bound(there_a);
    result("across mounts", rename(DIR2 "/in", there_a));
    result("link across mounts", link("/dev/full", there_a));
    char there_full[64];
    snprintf(there_full, sizeof there_full, "%s/full", base);
    result("link there", link(there_full, there_a));
    show(A);
    result("rename there", rename(there_a, there_b));
    show(A);
    show(B);

    fflush(stdout);
    pid_t child = fork();
    if (!child) {
        if (setgid(65534) || setuid(65534)) _exit(1);
        result("nobody's unlink", unlink(B));
        result("nobody's rename", rename(B, A));
        /* Its link is EPERM or EACCES by fs.protected_hardlinks, which the
           machine sets: a unit test has both. */
        _exit(0);
    }
    waitpid(child, NULL, 0);
    int moved = rename("/dev/full", A);
    int gone = failed(access("/dev/full", F_OK));
    int back = rename(A, "/dev/full");
    printf("its own name: moved=%d gone=%d back=%d\n", moved, gone, back);
    result("unlink there", unlink(there_b));
    show(B);
    held("full", full);
    removed(DIR2 "/in");
    held("full", full);
    result("rmdir", rmdir(DIR2));
    show("/dev/full");
    show("/dev/zero");
    umount2(base, MNT_DETACH);
    rmdir(base);
    return 0;
}
