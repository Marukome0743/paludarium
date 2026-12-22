/* Mounts of /dev away from where it is: what is on pts, shm and mqueue there
   (their empty directories, or with MS_REC or AT_RECURSIVE the mounts), and
   what its ptmx opens. All of it is in a mount namespace of its own, so it
   needs CAP_SYS_ADMIN. Each result is 0 or the errno. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

static int failed(long r) { return r < 0 ? errno : 0; }
static char base[] = "/tmp/dev-mounts-XXXXXX";
static const char *at(const char *name) {
    static char buf[8][256];
    static int n;
    char *b = buf[n++ % 8];
    snprintf(b, 256, "%s/%s", base, name);
    return b;
}
/* Opens path as a ptmx: its open, its slave's by TIOCGPTPEER and its number's. */
static void ptmx(const char *label, const char *path) {
    int fd = open(path, O_RDWR | O_NOCTTY);
    printf("%s open=%d", label, failed(fd));
    if (fd >= 0) {
        int zero = 0, n = -1;
        ioctl(fd, TIOCSPTLCK, &zero);
        int got = failed(ioctl(fd, TIOCGPTN, &n));
        int peer = ioctl(fd, 0x5441, O_RDWR | O_NOCTTY);
        int refused = failed(peer);
        printf(" number=%d peer=%d", got, refused);
        if (peer >= 0) {
            char link[64], name[256];
            snprintf(link, sizeof link, "/proc/self/fd/%d", peer);
            ssize_t len = readlink(link, name, sizeof name - 1);
            name[len < 0 ? 0 : len] = 0;
            char *slash = strrchr(name, '/');
            if (slash) *slash = 0;
            printf(" in=%s", !strncmp(name, base, strlen(base)) ? name + strlen(base) : name);
            close(peer);
        }
        close(fd);
    }
    printf("\n");
}
static void directory(const char *dir, const char *name) {
    char path[300];
    struct stat st, top;
    struct statfs fs;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    int s = failed(stat(path, &st)), entries = -1;
    stat(dir, &top);
    DIR *d = opendir(path);
    if (d) {
        entries = 0;
        while (readdir(d)) entries++;
        closedir(d);
    }
    printf("  %s stat=%d", name, s);
    if (!s)
        printf(" mode=%o uid=%d gid=%d nlink=%d dev-as-top=%d entries=%s type=%lx", st.st_mode, (int)st.st_uid,
               (int)st.st_gid, (int)st.st_nlink, st.st_dev == top.st_dev,
               st.st_dev != top.st_dev ? "its own" : entries == 2 ? "none" : "some", statfs(path, &fs) ? 0L : (long)fs.f_type);
    printf("\n");
}
static void below(const char *label, const char *dir) {
    char path[300];
    printf("%s\n", label);
    directory(dir, "pts");
    directory(dir, "shm");
    directory(dir, "mqueue");
    snprintf(path, sizeof path, "%s/pts/ptmx", dir);
    ptmx("  pts/ptmx", path);
    snprintf(path, sizeof path, "%s/ptmx", dir);
    ptmx("  ptmx", path);
    snprintf(path, sizeof path, "%s/shm/dev-mounts-shm", dir);
    printf("  shm file access=%d\n", failed(access(path, F_OK)));
}
/* The mounts at or below this program's directory: root, place and type (the
   flags of /dev's are the machine's), but for what else is mounted in /dev. */
static void mounts(const char *label) {
    char line[1024];
    FILE *f = fopen("/proc/self/mountinfo", "r");
    printf("%s mounts:", label);
    while (f && fgets(line, sizeof line, f)) {
        char root[256], place[256], *kind = strstr(line, " - ");
        if (sscanf(line, "%*d %*d %*s %255s %255s", root, place) != 2) continue;
        if (strncmp(place, base, strlen(base)) || !kind) continue;
        kind += 3;
        if (strstr(place, "hugepages")) continue;
        kind[strcspn(kind, " ")] = 0;
        printf(" [%s %s %s]", root, place + strlen(base), kind);
    }
    if (f) fclose(f);
    printf("\n");
}
static void unmount(const char *name) { printf("umount %s=%d\n", name, failed(umount2(at(name), MNT_DETACH))); }

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) {
        printf("namespace: %d\n", errno);
        return 1;
    }
    if (!mkdtemp(base) || mkdir(at("d"), 0755) || mkdir(at("p"), 0755) || mkdir(at("s"), 0755)) return 2;
    close(open("/dev/shm/dev-mounts-shm", O_WRONLY | O_CREAT, 0600));
    close(open(at("f"), O_WRONLY | O_CREAT, 0600));
    close(open(at("s/ptmx"), O_WRONLY | O_CREAT, 0600));
    mkdir(at("s/pts"), 0755);

    below("own /dev", "/dev");
    printf("bind=%d\n", failed(mount("/dev", at("d"), NULL, MS_BIND, NULL)));
    below("bind", at("d"));
    const char *inside[] = {"d/pts/dev-mounts", "d/shm/dev-mounts", "d/mqueue/dev-mounts"};
    for (int i = 0; i < 3; i++) {
        int made = failed(mkdir(at(inside[i]), 0755)), removed = failed(rmdir(at(inside[i])));
        printf("%s mkdir=%d rmdir=%d\n", inside[i], made, removed);
    }
    /* Mounted on in /dev, so in use here too. */
    const char *busy[] = {"d/pts", "d/shm", "d/mqueue"};
    for (int i = 0; i < 3; i++) {
        int removed = failed(rmdir(at(busy[i]))), renamed = failed(rename(at(busy[i]), at("d/dev-mounts")));
        printf("%s rmdir=%d rename=%d\n", busy[i], removed, renamed);
    }
    mounts("bind");
    /* A devpts put beside it is found, in this mount only. */
    printf("devpts on bind=%d\n", failed(mount("/dev/pts", at("d/pts"), NULL, MS_BIND, NULL)));
    below("bind with devpts", at("d"));
    /* The slave is looked for as TIOCGPTPEER is made. */
    int master = open(at("d/ptmx"), O_RDWR | O_NOCTTY), zero = 0;
    printf("master=%d", failed(master));
    printf(" unlock=%d", failed(ioctl(master, TIOCSPTLCK, &zero)));
    int slave = ioctl(master, 0x5441, O_RDWR | O_NOCTTY);
    printf(" peer=%d\n", failed(slave));
    close(slave);
    unmount("d/pts");
    printf("peer without pts=%d\n", failed(ioctl(master, 0x5441, O_RDWR | O_NOCTTY)));
    close(master);
    unmount("d");

    printf("rbind=%d\n", failed(mount("/dev", at("d"), NULL, MS_BIND | MS_REC, NULL)));
    below("rbind", at("d"));
    mounts("rbind");
    printf("umount busy=%d\n", failed(umount(at("d"))));
    printf("umount pts=%d\n", failed(umount(at("d/pts"))));
    below("rbind without pts", at("d"));
    unmount("d");
    mounts("after");

    printf("devtmpfs=%d\n", failed(mount("none", at("d"), "devtmpfs", 0, NULL)));
    below("devtmpfs", at("d"));
    unmount("d");

    printf("bind of a bind=%d", failed(mount("/dev", at("d"), NULL, MS_BIND | MS_REC, NULL)));
    printf(" %d\n", failed(mount(at("d"), at("s/pts"), NULL, MS_BIND | MS_REC, NULL)));
    mounts("bind of a bind");
    unmount("s/pts");
    unmount("d");

    /* ptmx bound on a file, alone and with a devpts beside it. */
    printf("file bind=%d\n", failed(mount("/dev/ptmx", at("f"), NULL, MS_BIND, NULL)));
    ptmx("file bind ptmx", at("f"));
    printf("file bind beside=%d", failed(mount("/dev/ptmx", at("s/ptmx"), NULL, MS_BIND, NULL)));
    printf(" %d\n", failed(mount("/dev/pts", at("s/pts"), NULL, MS_BIND, NULL)));
    ptmx("file bind beside ptmx", at("s/ptmx"));
    unmount("s/ptmx");
    printf("devpts file bind=%d\n", failed(mount("/dev/pts/ptmx", at("s/ptmx"), NULL, MS_BIND, NULL)));
    ptmx("devpts file bind ptmx", at("s/ptmx"));

    for (int recursive = 0; recursive < 2; recursive++) {
        int tree = (int)syscall(428, AT_FDCWD, "/dev", 1 | (recursive ? 0x8000 : 0));
        printf("open_tree recursive=%d errno=%d", recursive, failed(tree));
        int fd = openat(tree, "ptmx", O_RDWR | O_NOCTTY);
        printf(" ptmx=%d", failed(fd));
        close(fd);
        fd = openat(tree, "pts/ptmx", O_RDWR | O_NOCTTY);
        printf(" pts/ptmx=%d\n", failed(fd));
        close(fd);
        printf("move=%d\n", failed(syscall(429, tree, "", AT_FDCWD, at("d"), 4)));
        below("moved", at("d"));
        mounts("moved");
        unmount("d");
        close(tree);
    }

    /* On a shared mount, a bind is on its peer too. */
    printf("tmpfs=%d", failed(mount("none", at("d"), "tmpfs", 0, NULL)));
    printf(" shared=%d", failed(mount(NULL, at("d"), NULL, MS_SHARED, NULL)));
    printf(" peer=%d", failed(mount(at("d"), at("p"), NULL, MS_BIND, NULL)));
    printf(" mkdir=%d\n", failed(mkdir(at("d/dev"), 0755)));
    for (int recursive = 0; recursive < 2; recursive++) {
        printf("shared bind=%d\n", failed(mount("/dev", at("d/dev"), NULL, MS_BIND | (recursive ? MS_REC : 0), NULL)));
        below("peer", at("p/dev"));
        mounts("shared");
        unmount("d/dev");
        mounts("shared after");
    }
    unmount("p");
    unmount("d");

    /* In a user namespace below, where the mounts are locked. */
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        printf("userns=%d", failed(unshare(CLONE_NEWUSER | CLONE_NEWNS)));
        const char *files[] = {"/proc/self/setgroups", "/proc/self/uid_map", "/proc/self/gid_map"};
        const char *texts[] = {"deny", "0 0 1", "0 0 1"};
        for (int i = 0; i < 3; i++) {
            int fd = open(files[i], O_WRONLY);
            printf(" %d", failed(write(fd, texts[i], strlen(texts[i]))));
            close(fd);
        }
        const char *from[] = {"/dev", "/dev/pts", "/dev/shm", "/dev/ptmx"};
        for (int i = 0; i < 4; i++) {
            const char *to = i == 3 ? at("f") : at("d");
            int plain = failed(mount(from[i], to, NULL, MS_BIND, NULL));
            if (!plain) umount2(to, MNT_DETACH);
            int all = failed(mount(from[i], to, NULL, MS_BIND | MS_REC, NULL));
            printf("\n%s bind=%d rbind=%d", from[i], plain, all);
            if (!all && !i) {
                printf("\n");
                below("userns rbind", to);
                printf("umount pts=%d", failed(umount2(at("d/pts"), MNT_DETACH)));
            }
            if (!all) printf(" umount=%d", failed(umount2(to, MNT_DETACH)));
        }
        printf("\n");
        _exit(0);
    }
    int status;
    waitpid(child, &status, 0);
    printf("userns status=%x\n", status);

    unlink("/dev/shm/dev-mounts-shm");
    /* /dev/shm without its tmpfs. */
    printf("umount own shm=%d\n", failed(umount2("/dev/shm", MNT_DETACH)));
    directory("/dev", "shm");
    unmount("f");
    unmount("s/ptmx");
    unmount("s/pts");
    const char *files[] = {"f", "s/ptmx"}, *directories[] = {"s/pts", "s", "p", "d", ""};
    for (int i = 0; i < 2; i++) printf("unlink %s=%d\n", files[i], failed(unlink(at(files[i]))));
    for (int i = 0; i < 5; i++) printf("rmdir %s=%d\n", directories[i], failed(rmdir(at(directories[i]))));
    return 0;
}
