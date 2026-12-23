/* Links of a removed folder or program: what the first probe left out. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
static char dir[] = "/tmp/removed-more-XXXXXX";
static ino_t meant;
static void look(const char *what, const char *link) {
    char name[PATH_MAX]; ssize_t n = readlink(link, name, sizeof name - 1); int why = n < 0 ? errno : 0; name[n < 0 ? 0 : n] = 0;
    struct stat s = {0}; int st = stat(link, &s) ? errno : 0;
    printf("%s: \"%s\" %d stat %d same %d links %d", what, strncmp(name, dir, sizeof dir - 1) ? name : name + sizeof dir - 1, why, st, s.st_ino == meant, (int)s.st_nlink);
    int fd = open(link, O_RDONLY); struct stat o = {0}; why = fd < 0 ? errno : 0; if (fd >= 0) fstat(fd, &o);
    printf(" open %d same %d\n", why, o.st_ino == meant); if (fd >= 0) close(fd);
    static const char *const more[] = {"/", "/.", "/..", "/../", "/../beside", "/./..", "/beside", "/../../"};
    for (int i = 0; i < 8; i++) {
        char p[PATH_MAX]; snprintf(p, sizeof p, "%s%s", link, more[i]);
        struct stat m = {0}; st = stat(p, &m) ? errno : 0; fd = open(p, O_RDONLY); why = fd < 0 ? errno : 0; if (fd >= 0) close(fd);
        printf("%s %s: stat %d same %d type %o open %d", what, more[i], st, m.st_ino == meant, m.st_mode >> 12, why);
        printf(" chdir %d\n", fork() ? (wait(NULL), 0) : (_exit(0), 0));
    }
    fflush(stdout);
}
static void made(const char *what, const char *link) {
    char p[PATH_MAX]; snprintf(p, sizeof p, "%s/new", link); printf("%s: mkdir in it %d", what, mkdir(p, 0755) ? errno : 0);
    snprintf(p, sizeof p, "%s/../new", link); printf(" beside it %d", mkdir(p, 0755) ? errno : 0); printf(" there %d", access("new", F_OK) ? errno : 0); rmdir("new");
    printf(" unlink %d", unlink(link) ? errno : 0); printf(" rmdir %d", rmdir(link) ? errno : 0); printf(" truncate %d\n", truncate(link, 0) ? errno : 0); fflush(stdout);
}
static pid_t in(const char *folder) { int p[2]; char b; if (pipe(p)) exit(1); fflush(stdout); pid_t c = fork(); if (!c) { if (chdir(folder)) _exit(1); if (write(p[1], "r", 1) != 1) _exit(1); for (;;) pause(); } if (read(p[0], &b, 1) != 1) printf("not ready\n"); close(p[0]); close(p[1]); return c; }
int main(int argc, char **argv) {
    if (argc > 1) { if (write(1, "r", 1) != 1) return 1; for (;;) pause(); }
    alarm(20); umask(0); if (!mkdtemp(dir) || chdir(dir)) return 1;
    char link[64]; struct stat s; mkdir("beside", 0755);
    mkdir("up", 0755); mkdir("up/f", 0755); mkdir("up/beside", 0755); stat("up/f", &s); meant = s.st_ino; pid_t c = in("up/f"); snprintf(link, sizeof link, "/proc/%d/cwd", (int)c);
    look("there", link); rename("up/f", "up/g"); look("renamed", link); rename("up", "moved"); look("folder above renamed", link);
    rmdir("moved/g"); look("removed", link); made("removed", link); mkdir("moved/g", 0755); look("new folder at its place", link); rmdir("moved/g");
    close(open("moved/g", O_CREAT | O_RDWR, 0600)); look("new file at its place", link); unlink("moved/g"); rename("moved", "again"); look("removed, folder above renamed", link);
    rmdir("again/beside"); rmdir("again"); look("removed, folder above too", link); kill(c, SIGKILL); waitpid(c, NULL, 0);
    char block[65536]; int from = open("/proc/self/exe", O_RDONLY), to = open("prog", O_CREAT | O_WRONLY, 0755); for (ssize_t n; (n = read(from, block, sizeof block)) > 0;) if (write(to, block, n) != n) return 1; close(from); close(to);
    stat("prog", &s); meant = s.st_ino; int p[2]; if (pipe(p)) return 1; fflush(stdout); c = fork(); if (!c) { dup2(p[1], 1); execl("prog", "prog", "x", (char *)NULL); _exit(1); } if (read(p[0], block, 1) != 1) return 1;
    snprintf(link, sizeof link, "/proc/%d/exe", (int)c); look("program", link);
    if (symlink("x", "s") || linkat(AT_FDCWD, "prog", AT_FDCWD, "second", 0)) return 1; unlink("prog"); look("program with another name", link); close(open("prog", O_CREAT | O_RDWR, 0600)); look("new file at the program's place", link);
    unlink("second"); look("removed program", link); made("removed program", link); kill(c, SIGKILL); waitpid(c, NULL, 0);
    unlink("prog"); unlink("s"); rmdir("beside"); if (chdir("/") || rmdir(dir)) printf("left something %d\n", errno); return 0;
}
