/* Trial only: `count` renames or removals, some with other files open.
 * Prints the count. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const char *n = argv[1];
    long count = atol(argv[3]);
    int bad = 0;
    mkdir("/tmp/bench", 0755);
    mkdir("/tmp/bench/a", 0755);
    mkdir("/tmp/bench/a/b", 0755);
    if (chdir("/tmp/bench/a/b")) return 4;
    close(open("f", O_CREAT | O_RDWR, 0644));
    if (strstr(n, "64"))
        for (int i = 0; i < 64; i++) {
            char name[16];
            snprintf(name, sizeof name, "../o%d", i);
            bad |= open(name, O_CREAT | O_RDWR, 0644) < 0;
        }
    char link[64] = "/proc/self/cwd";
    int kept = open("f", O_RDONLY);
    if (strstr(n, "fd"))
        snprintf(link, sizeof link, "/proc/self/fd/%d", kept);
    if (strstr(n, "ruled")) {
        unsigned long long handled = 1ull << 2 | 1ull << 3;
        struct __attribute__((packed)) { unsigned long long access; int fd; } rule = {handled, open("/", O_PATH)};
        int rules = (int)syscall(444, &handled, sizeof handled, 0);
        bad |= rules < 0 || syscall(445, rules, 1, &rule, 0) || prctl(38, 1, 0, 0, 0) || syscall(446, rules, 0);
    }
    mkdir("m", 0755);
    for (long i = 0; i < count; i++) {
        if (!strncmp(n, "link", 4)) {
            int fd = open(link, O_RDONLY);
            bad |= fd < 0;
            close(fd);
        } else if (!strncmp(n, "null", 4) || !strncmp(n, "version", 7)) {
            int fd = open(n[0] == 'n' ? "/dev/null" : "/proc/version", O_RDONLY);
            bad |= fd < 0;
            close(fd);
        } else if (!strncmp(n, "mount", 5)) {
            bad |= mount("/tmp/bench/a", "m", 0, MS_BIND, 0) || umount2("m", 0);
        } else if (!strncmp(n, "unshare", 7)) {
            bad |= unshare(CLONE_NEWNS);
        } else if (!strncmp(n, "rename", 6)) {
            bad |= rename(i & 1 ? "g" : "f", i & 1 ? "f" : "g");
        } else if (!strncmp(n, "opened", 6)) {
            int fd = open(i & 1 ? "g" : "f", O_RDONLY);
            bad |= fd < 0 || rename(i & 1 ? "g" : "f", i & 1 ? "f" : "g");
            close(fd);
        } else if (!strncmp(n, "held", 4)) {
            int fd = open("t", O_CREAT | O_RDWR, 0644);
            bad |= fd < 0 || unlink("t");
            close(fd);
        } else if (!strncmp(n, "remove", 6)) {
            int fd = open("t", O_CREAT | O_RDWR, 0644);
            close(fd);
            bad |= fd < 0 || unlink("t");
        } else {
            int fd = open("/tmp/bench/a/b", O_RDONLY);
            bad |= fd < 0;
            close(fd);
        }
    }
    if (count & 1 && (!strncmp(n, "rename", 6) || !strncmp(n, "opened", 6))) bad |= rename("g", "f");
    if (bad) return 5;
    printf("%ld\n", count);
    return 0;
}
