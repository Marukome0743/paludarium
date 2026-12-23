/* The cwd, exe and root links of a process whose folder or program was
 * removed: this process's own and another's. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <grp.h>

#define USER 1000

static char dir[] = "/tmp/removed-links-XXXXXX";

static void become_user(void) {
    if (setgroups(0, NULL) || setresgid(USER, USER, USER) || setresuid(USER, USER, USER)) printf("user: %d\n", errno);
    prctl(PR_SET_DUMPABLE, 1);
}
static void copy_program(const char *name, mode_t mode) {
    char buf[65536];
    int from = open("/proc/self/exe", O_RDONLY), to = open(name, O_WRONLY | O_CREAT | O_EXCL, 0700);
    for (ssize_t n; (n = read(from, buf, sizeof buf)) > 0;)
        if (write(to, buf, (size_t)n) != n) printf("copy: %d\n", errno);
    fchmod(to, mode);
    close(from);
    close(to);
}
/* What each way to open the link gives, and the file it leads to. */
static void rows(const char *what, const char *link) {
    static const struct { const char *name; int flags; } ways[] = {
        {"read", O_RDONLY}, {"path", O_PATH}, {"folder", O_RDONLY | O_DIRECTORY}, {"both", O_RDWR},
        {"empty", O_WRONLY | O_TRUNC}, {"not followed", O_NOFOLLOW}, {"new", O_RDWR | O_CREAT | O_EXCL},
        {"made", O_RDWR | O_CREAT}, {"temporary", O_TMPFILE | O_RDWR},
    };
    char name[PATH_MAX];
    struct stat s = {0};
    int why = stat(link, &s) ? errno : 0;
    printf("%s: stat %d type %o links %d size %d", what, why, s.st_mode >> 12, (int)s.st_nlink, s.st_size > 0);
    ssize_t len = readlink(link, name, sizeof name - 1);
    why = len < 0 ? errno : 0;
    name[len < 0 ? 0 : len] = 0;
    printf(" named \"%s\" %d", strncmp(name, dir, sizeof dir - 1) ? name : name + sizeof dir - 1, why);
    printf(" access %d", access(link, R_OK) ? errno : 0);
    printf(" chmod %d\n", chmod(link, s.st_mode & 07777) ? errno : 0);
    for (size_t i = 0; i < sizeof ways / sizeof *ways; i++) {
        int fd = open(link, ways[i].flags, 0600);
        why = fd < 0 ? errno : 0;
        struct stat found = {0};
        if (fd >= 0) fstat(fd, &found);
        printf("%s, %s: %d same %d\n", what, ways[i].name, why, fd >= 0 && found.st_ino == s.st_ino);
        if (fd >= 0) close(fd);
    }
    char below[PATH_MAX];
    snprintf(below, sizeof below, "%s/..", link);
    int fd = open(below, O_RDONLY | O_DIRECTORY);
    printf("%s, above: %d\n", what, fd < 0 ? errno : 0);
    if (fd >= 0) close(fd);
    snprintf(below, sizeof below, "%s/new", link);
    fd = open(below, O_RDWR | O_CREAT, 0600);
    printf("%s, made in it: %d\n", what, fd < 0 ? errno : 0);
    if (fd >= 0) close(fd);
    fflush(stdout);
}
static void runs(const char *what, const char *link) {
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        execl(link, "removed-links", "ran", (char *)NULL);
        printf("%s, run: %d\n", what, errno);
        fflush(stdout);
        _exit(0);
    }
    waitpid(child, NULL, 0);
}
/* A process of the user, with the folder or program given. */
static pid_t holder(const char *folder, const char *root, const char *program) {
    int ready[2];
    char byte;
    if (pipe(ready)) printf("pipe: %d\n", errno);
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        int at = program ? open(program, O_PATH | O_CLOEXEC) : -1;
        if ((folder && chdir(folder)) || (root && (chroot(root) || chdir("/")))) printf("enter: %d\n", errno);
        become_user();
        dup2(ready[1], 1);
        if (program) {
            char *args[] = {"removed-links", "hold", NULL}, *none[] = {NULL};
            fexecve(at, args, none);
            _exit(1);
        }
        if (write(1, "r", 1) != 1) _exit(1);
        for (;;) pause();
    }
    close(ready[1]);
    if (read(ready[0], &byte, 1) != 1) printf("not ready\n");
    close(ready[0]);
    return child;
}

/* Entering a removed folder: by its descriptor and by another's link. */
static void entered(void) {
    mkdir("gone", 0755);
    struct stat s, here;
    int fd = open("gone", O_RDONLY | O_DIRECTORY);
    fstat(fd, &s);
    pid_t child = holder("gone", NULL, NULL);
    rmdir("gone");
    char link[64], name[PATH_MAX];
    snprintf(link, sizeof link, "/proc/%d/cwd", (int)child);
    for (int by_link = 0; by_link < 2; by_link++) {
        int why = (by_link ? chdir(link) : fchdir(fd)) ? errno : 0;
        printf("entered %s: %d", by_link ? "by link" : "by descriptor", why);
        if (by_link) close(fd);
        why = stat(".", &here) ? errno : 0;
        printf(" stat %d same %d links %d", why, here.st_ino == s.st_ino, (int)here.st_nlink);
        why = syscall(SYS_getcwd, name, sizeof name) < 0 ? errno : 0;
        printf(" getcwd %d", why);
        int new = open("new", O_CREAT | O_RDWR, 0600);
        printf(" made in it %d", new < 0 ? errno : 0);
        why = chdir("..") ? errno : 0;
        printf(" left %d", why);
        why = chdir(dir) ? errno : 0;
        printf(" %d\n", why);
    }
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
}
static int above_gone; /* `..` leads to a removed folder: left out, see limitations.md. */
static void look(const char *what, const char *link, ino_t meant) {
    static const char *const more[] = {"", "/", "/.", "/..", "/../beside", "/./..", "/beside"};
    char path[PATH_MAX], name[PATH_MAX];
    ssize_t len = readlink(link, name, sizeof name - 1);
    name[len < 0 ? 0 : len] = 0;
    printf("%s: \"%s\"", what, strncmp(name, dir, sizeof dir - 1) ? name : name + sizeof dir - 1);
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) {
        struct stat s = {0};
        if (above_gone && strstr(more[i], "..")) continue;
        snprintf(path, sizeof path, "%s%s", link, more[i]);
        int why = stat(path, &s) ? errno : 0, fd = open(path, O_RDONLY), opened = fd < 0 ? errno : 0;
        if (fd >= 0) close(fd);
        printf(" [%s] %d %d %d", more[i], why, s.st_ino == meant, opened);
    }
    printf("\n");
}
/* Another file at the removed one's name, and the folder above it moved and
 * removed. */
static void replaced(void) {
    char link[64];
    struct stat s;
    mkdir("up", 0755);
    mkdir("up/f", 0755);
    mkdir("up/beside", 0755);
    stat("up/f", &s);
    pid_t child = holder("up/f", NULL, NULL);
    snprintf(link, sizeof link, "/proc/%d/cwd", (int)child);
    rename("up/f", "up/g");
    look("renamed", link, s.st_ino);
    rmdir("up/g");
    mkdir("up/g", 0755);
    look("a new folder there", link, s.st_ino);
    rmdir("up/g");
    close(open("up/g", O_CREAT | O_RDWR, 0600));
    look("a new file there", link, s.st_ino);
    unlink("up/g");
    rename("up", "moved");
    look("the folder above renamed", link, s.st_ino);
    rmdir("moved/beside");
    int why = rmdir("moved") ? errno : 0;
    printf("removed above: %d\n", why);
    above_gone = 1;
    look("the folder above removed", link, s.st_ino);
    above_gone = 0;
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    copy_program("program", 0755);
    stat("program", &s);
    child = holder(NULL, NULL, "program");
    snprintf(link, sizeof link, "/proc/%d/exe", (int)child);
    if (linkat(AT_FDCWD, "program", AT_FDCWD, "second", 0)) printf("link: %d\n", errno);
    unlink("program");
    look("a program with another name", link, s.st_ino);
    close(open("program", O_CREAT | O_RDWR, 0600));
    look("a new file at its name", link, s.st_ino);
    unlink("second");
    look("a removed program", link, s.st_ino);
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    unlink("program");
}

/* The working directory as calls take it by an empty path, or by ".": while
 * it is there, once it is removed, and once another has its name. */
static void itself(const char *where, int handles) {
    static const char *const states[] = {"there", "removed", "replaced"};
    static const char *const paths[] = {"", ".", NULL};
    mkdir("base", 0700);
    struct stat meant, s;
    if (stat("base", &meant) || chdir("base")) printf("enter: %d\n", errno);
    for (int state = 0; state < 3; state++) {
        if (state == 1 && rmdir("../base")) printf("rmdir: %d\n", errno);
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/base", !strcmp(where, "tmpfs") ? dir : "/tmp/removed-links-base");
        if (state == 2 && mkdir(path, 0755)) printf("mkdir: %d\n", errno);
        for (int i = 0; i < 3; i++) {
            const char *way = paths[i];
            printf("%s, %s, %s:", where, states[state], way ? *way ? way : "empty" : "null");
            memset(&s, 0, sizeof s);
            int why = syscall(SYS_newfstatat, AT_FDCWD, way, &s, AT_EMPTY_PATH) ? errno : 0;
            int same = s.st_ino == meant.st_ino && s.st_dev == meant.st_dev;
            printf(" stat %d same %d links %d mode %o", why, same, (int)s.st_nlink, s.st_mode);
            struct statx x = {0};
            why = syscall(SYS_statx, AT_FDCWD, way, AT_EMPTY_PATH, STATX_BASIC_STATS, &x) ? errno : 0;
            same = x.stx_ino == meant.st_ino;
            printf(" statx %d same %d links %d", why, same, (int)x.stx_nlink);
            why = syscall(439, AT_FDCWD, way, R_OK, AT_EMPTY_PATH) ? errno : 0;
            printf(" access %d", why);
            why = syscall(452, AT_FDCWD, way, 0711, AT_EMPTY_PATH) ? errno : 0;
            printf(" chmod %d", why);
            why = syscall(SYS_fchownat, AT_FDCWD, way, 5, 6, AT_EMPTY_PATH) ? errno : 0;
            printf(" chown %d", why);
            const struct timespec times[2] = {{7, 0}, {8, 0}};
            why = syscall(SYS_utimensat, AT_FDCWD, way, times, AT_EMPTY_PATH) ? errno : 0;
            printf(" times %d", why);
            why = fstatat(AT_FDCWD, "", &s, AT_EMPTY_PATH) ? errno : 0;
            printf(" then %d %o %d %d %d", why, s.st_mode, (int)s.st_uid, (int)s.st_gid, (int)s.st_mtime);
            if (handles) {
                struct { struct file_handle h; unsigned char bytes[128]; } h = {.h = {.handle_bytes = 128}};
                int mount = 0;
                why = syscall(SYS_name_to_handle_at, AT_FDCWD, way, &h.h, &mount, AT_EMPTY_PATH) ? errno : 0;
                printf(" handle %d", why);
            }
            printf("\n");
            if (chmod("/proc/self/cwd", 0700) || chown("/proc/self/cwd", 0, 0)) printf("back: %d\n", errno);
        }
        if (state == 2) rmdir(path);
    }
    fflush(stdout);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "ran")) {
        printf("it ran\n");
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "hold")) {
        if (write(1, "r", 1) != 1) return 1;
        for (;;) pause();
    }
    alarm(20);
    umask(0);
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) printf("no namespace: %d\n", errno);
    if (mkdir("/tmp/removed-links-base", 0755) || chdir("/tmp/removed-links-base")) return 1;
    itself("the root's", 0);
    if (chdir("/") || rmdir("/tmp/removed-links-base")) printf("left the base behind: %d\n", errno);
    if (!mkdtemp(dir) || mount("t", dir, "tmpfs", 0, "mode=755") || chdir(dir)) return 1;
    static const struct { const char *name; mode_t folder, program; } modes[] = {{"open", 0755, 0755}, {"shut", 0700, 0711}};
    char link[64], what[64];
    for (int m = 0; m < 2; m++) {
        mkdir("folder", modes[m].folder);
        mkdir("top", modes[m].folder);
        copy_program("program", modes[m].program);
        pid_t held[3] = {holder("folder", NULL, NULL), holder(NULL, "top", NULL), holder(NULL, NULL, "program")};
        rmdir("folder");
        rmdir("top");
        unlink("program");
        static const char *const links[] = {"cwd", "root", "exe"};
        for (int i = 0; i < 3; i++)
            for (int user = 0; user < 2; user++) {
                fflush(stdout);
                pid_t child = fork();
                if (child == 0) {
                    if (user) become_user();
                    snprintf(link, sizeof link, "/proc/%d/%s", (int)held[i], links[i]);
                    snprintf(what, sizeof what, "%s %s, user %d", modes[m].name, links[i], user);
                    rows(what, link);
                    if (i == 2) runs(what, link);
                    _exit(0);
                }
                waitpid(child, NULL, 0);
            }
        for (int i = 0; i < 3; i++) {
            kill(held[i], SIGKILL);
            waitpid(held[i], NULL, 0);
        }
        /* The process's own. */
        for (int user = 0; user < 2; user++) {
            mkdir("folder", modes[m].folder);
            fflush(stdout);
            pid_t child = fork();
            if (child == 0) {
                if (chdir("folder") || rmdir("../folder")) printf("enter: %d\n", errno);
                if (user) become_user();
                snprintf(what, sizeof what, "%s own cwd, user %d", modes[m].name, user);
                rows(what, "/proc/self/cwd");
                _exit(0);
            }
            waitpid(child, NULL, 0);
        }
    }
    entered();
    replaced();
    if (chdir(dir)) printf("back: %d\n", errno);
    itself("tmpfs", 1);
    if (chdir("/") || umount2(dir, MNT_DETACH) || rmdir(dir)) printf("left something behind: %d\n", errno);
    return 0;
}
