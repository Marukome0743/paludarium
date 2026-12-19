// Probe: open_tree(OPEN_TREE_CLONE) of a removed file or directory.
// probe <base directory>; run as root. Prints errno values and names, with the
// random directory replaced by "D".
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <unistd.h>

#define OT_CLONE 1
#define AT_REC 0x8000
#define MM_F_EMPTY 0x4

static char base[4096];

static long otree(int dfd, const char *p, unsigned flags) { return syscall(428, dfd, p, flags); }
static long mmove(int from, const char *fp, int to, const char *tp, unsigned flags) {
    return syscall(429, from, fp, to, tp, flags);
}
static int e(long rc) { return rc < 0 ? errno : 0; }

static void clean(const char *in, char *out, size_t n) {
    size_t bl = strlen(base), o = 0;
    for (size_t i = 0; in[i] && o + 2 < n;) {
        if (!strncmp(in + i, base, bl)) {
            out[o++] = 'D';
            i += bl;
        } else
            out[o++] = in[i++];
    }
    out[o] = 0;
}

static void link_of(const char *what, int fd) {
    char p[64], l[4096], c[4096];
    snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(p, l, sizeof l - 1);
    if (n < 0) {
        printf("%s link errno=%d\n", what, errno);
        return;
    }
    l[n] = 0;
    clean(l, c, sizeof c);
    printf("%s link=\"%s\"\n", what, c);
}

static void mountinfo_of(const char *what, const char *point) {
    FILE *f = fopen("/proc/self/mountinfo", "r");
    char line[8192], c[8192];
    int found = 0;
    while (f && fgets(line, sizeof line, f)) {
        char root[4096], mp[4096];
        if (sscanf(line, "%*s %*s %*s %4095s %4095s", root, mp) != 2) continue;
        if (strcmp(mp, point)) continue;
        line[strcspn(line, "\n")] = 0;
        char *rest = strchr(line, ' ');
        rest = strchr(rest + 1, ' ');
        rest = strchr(rest + 1, ' ');
        clean(rest + 1, c, sizeof c);
        printf("%s mountinfo:%s\n", what, c);
        found++;
    }
    if (!found) printf("%s mountinfo: none\n", what);
    if (f) fclose(f);
}

static void st(const char *what, int fd, ino_t ino) {
    struct stat s;
    if (fstat(fd, &s)) {
        printf("%s fstat errno=%d\n", what, errno);
        return;
    }
    printf("%s same=%d nlink=%lu type=%o\n", what, s.st_ino == ino, (unsigned long)s.st_nlink, s.st_mode & S_IFMT);
}

static void file_rows(void) {
    char victim[4200], target[4200], dtarget[4200], path[64];
    snprintf(victim, sizeof victim, "%s/victim", base);
    snprintf(target, sizeof target, "%s/target", base);
    snprintf(dtarget, sizeof dtarget, "%s/dirtarget", base);
    int fd = open(victim, O_RDWR | O_CREAT, 0644);
    write(fd, "hello", 5);
    struct stat s;
    fstat(fd, &s);
    ino_t ino = s.st_ino;
    unlink(victim);
    int tfd = open(target, O_RDWR | O_CREAT, 0644);
    write(tfd, "tgt", 3);
    struct stat ts;
    fstat(tfd, &ts);
    close(tfd);
    mkdir(dtarget, 0755);

    long plain = otree(fd, "", AT_EMPTY_PATH);
    printf("file plain=%d\n", e(plain));
    if (plain >= 0) link_of("file plain", (int)plain);
    long rec = otree(fd, "", AT_EMPTY_PATH | OT_CLONE | AT_REC);
    printf("file recursive=%d\n", e(rec));
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    long via = otree(AT_FDCWD, path, OT_CLONE);
    printf("file via-proc=%d\n", e(via));
    if (via >= 0) link_of("file via-proc", (int)via);
    long nt = otree(fd, "", AT_EMPTY_PATH | OT_CLONE);
    printf("file clone=%d\n", e(nt));
    if (nt < 0) return;
    st("file clone", (int)nt, ino);
    link_of("file clone", (int)nt);
    long again = otree((int)nt, "", AT_EMPTY_PATH | OT_CLONE);
    printf("file clone-of-clone=%d\n", e(again));
    if (again >= 0) link_of("file clone-of-clone", (int)again);
    int reopen = openat((int)nt, "", O_RDONLY | 0);
    printf("file openat-empty=%d\n", e(reopen));
    snprintf(path, sizeof path, "/proc/self/fd/%ld", nt);
    int byproc = open(path, O_RDWR);
    printf("file open-proc=%d\n", e(byproc));
    if (byproc >= 0) {
        char b[8] = {0};
        pread(byproc, b, 5, 0);
        printf("file open-proc read=\"%s\"\n", b);
        link_of("file open-proc", byproc);
        close(byproc);
    }
    printf("file linkat=%d\n", e(linkat((int)nt, "", AT_FDCWD, "relink-unused", AT_EMPTY_PATH)));
    printf("file onto-dir=%d\n", e(mmove((int)nt, "", AT_FDCWD, dtarget, MM_F_EMPTY)));
    int mv = e(mmove((int)nt, "", AT_FDCWD, target, MM_F_EMPTY));
    printf("file move=%d\n", mv);
    if (mv) return;
    link_of("file clone after move", (int)nt);
    struct stat a;
    if (stat(target, &a)) printf("target stat errno=%d\n", errno);
    else printf("target same=%d nlink=%lu\n", a.st_ino == ino, (unsigned long)a.st_nlink);
    mountinfo_of("target", target);
    int t = open(target, O_RDWR);
    printf("target open=%d\n", e(t));
    if (t >= 0) {
        char b[8] = {0};
        pread(t, b, 5, 0);
        printf("target read=\"%s\"\n", b);
        pwrite(t, "X", 1, 0);
        pread(fd, b, 5, 0);
        printf("first sees=\"%s\"\n", b);
        pwrite(fd, "Y", 1, 1);
        pread(t, b, 5, 0);
        printf("target sees=\"%s\"\n", b);
        link_of("target open", t);
        st("target open", t, ino);
        close(t);
    }
    printf("target unlink=%d\n", e(unlink(target)));
    char other[4300];
    snprintf(other, sizeof other, "%s/other", base);
    close(open(other, O_CREAT | O_WRONLY, 0644));
    printf("target rename-over=%d\n", e(rename(other, target)));
    printf("target rename-away=%d\n", e(rename(target, other)));
    printf("target umount=%d\n", e(umount2(target, 0)));
    if (stat(target, &a)) printf("target after stat errno=%d\n", errno);
    else printf("target after same-as-old-target=%d\n", a.st_ino == ts.st_ino);
    link_of("file clone after umount", (int)nt);
}

static void dir_rows(void) {
    char dir[4200], dtarget[4200], made[4300];
    snprintf(dir, sizeof dir, "%s/gone", base);
    snprintf(dtarget, sizeof dtarget, "%s/dtarget", base);
    mkdir(dir, 0755);
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    struct stat s;
    fstat(dfd, &s);
    ino_t ino = s.st_ino;
    rmdir(dir);
    mkdir(dtarget, 0755);
    long nt = otree(dfd, "", AT_EMPTY_PATH | OT_CLONE);
    printf("dir clone=%d\n", e(nt));
    if (nt < 0) return;
    st("dir clone", (int)nt, ino);
    link_of("dir clone", (int)nt);
    printf("dir mkdirat=%d\n", e(mkdirat((int)nt, "x", 0755)));
    printf("dir creat=%d\n", e(openat((int)nt, "x", O_CREAT | O_WRONLY, 0644)));
    int ls = openat((int)nt, ".", O_RDONLY | O_DIRECTORY);
    printf("dir open-dot=%d\n", e(ls));
    if (ls >= 0) {
        DIR *d = fdopendir(ls);
        int n = 0;
        while (d && readdir(d)) n++;
        printf("dir entries=%d\n", n);
        if (d) closedir(d);
    }
    int mv = e(mmove((int)nt, "", AT_FDCWD, dtarget, MM_F_EMPTY));
    printf("dir move=%d\n", mv);
    if (mv) return;
    mountinfo_of("dtarget", dtarget);
    snprintf(made, sizeof made, "%s/x", dtarget);
    printf("dtarget mkdir=%d\n", e(mkdir(made, 0755)));
    printf("dtarget creat=%d\n", e(open(made, O_CREAT | O_WRONLY, 0644)));
    DIR *d = opendir(dtarget);
    int n = 0;
    while (d && readdir(d)) n++;
    printf("dtarget opendir=%d entries=%d\n", d ? 0 : errno, n);
    if (d) {
        link_of("dtarget open", dirfd(d));
        closedir(d);
    }
    printf("dtarget chdir=%d\n", e(chdir(dtarget)));
    char cwd[4096], c[4096];
    if (getcwd(cwd, sizeof cwd)) {
        clean(cwd, c, sizeof c);
        printf("dtarget getcwd=\"%s\"\n", c);
    } else
        printf("dtarget getcwd errno=%d\n", errno);
    chdir("/");
    printf("dtarget rmdir=%d\n", e(rmdir(dtarget)));
    printf("dtarget umount=%d\n", e(umount2(dtarget, 0)));
}

static void other_rows(void) {
    int m = memfd_create("m", 0), p[2], sv[2];
    pipe(p);
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    printf("memfd=%d pipe=%d socket=%d\n", e(otree(m, "", AT_EMPTY_PATH | OT_CLONE)),
           e(otree(p[0], "", AT_EMPTY_PATH | OT_CLONE)), e(otree(sv[0], "", AT_EMPTY_PATH | OT_CLONE)));
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) return 2;
    printf("unshare=%d\n", e(unshare(CLONE_NEWNS)));
    printf("private=%d\n", e(mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)));
    snprintf(base, sizeof base, "%s/d1probe-XXXXXX", argv[1]);
    if (!mkdtemp(base)) {
        printf("mkdtemp errno=%d\n", errno);
        return 1;
    }
    struct statfs f;
    statfs(base, &f);
    printf("== %s fs=0x%lx\n", argv[1], (unsigned long)f.f_type);
    file_rows();
    dir_rows();
    other_rows();
    return 0;
}
