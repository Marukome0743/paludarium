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
#include <sys/prctl.h>
#include <sys/stat.h>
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
    printf(" named \"%s\" %d access %d", strncmp(name, dir, sizeof dir - 1) ? name : name + sizeof dir - 1, why,
           access(link, R_OK) ? errno : 0);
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
    if (!mkdtemp(dir) || chmod(dir, 0755) || chdir(dir)) return 1;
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
    if (chdir("/") || rmdir(dir)) printf("left something behind: %d\n", errno);
    return 0;
}
