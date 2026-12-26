/* Trial only: `count` opens of one kind. Prints the count. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fanotify.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const char *n = argv[1];
    long count = atol(argv[3]);
    int bad = 0;
    mkdir("/tmp/bench", 0755);
    int fd = open("/tmp/bench/f", O_CREAT | O_RDWR, 0644), other = open("/tmp/bench/g", O_CREAT | O_RDWR, 0644);
    if (fd < 0 || other < 0 || write(fd, "bytes", 5) != 5) return 4;
    if (!strcmp(argv[2], "asked")) {
        int group = fanotify_init(FAN_CLASS_CONTENT, O_RDONLY);
        if (group < 0 || fanotify_mark(group, FAN_MARK_ADD, FAN_OPEN_PERM, AT_FDCWD, "/tmp/bench/g")) return 3;
    }
    if (!strcmp(n, "open")) for (long i = 0; i < count; i++) bad |= close(open("/tmp/bench/f", O_RDWR));
    else if (!strcmp(n, "read")) for (long i = 0; i < count; i++) bad |= close(open("/tmp/bench/f", O_RDONLY));
    else if (!strcmp(n, "make")) for (long i = 0; i < count; i++) bad |= close(open("/tmp/bench/n", O_CREAT | O_RDWR, 0644)) | unlink("/tmp/bench/n");
    else if (!strcmp(n, "trunc")) for (long i = 0; i < count; i++) bad |= close(open("/tmp/bench/f", O_WRONLY | O_TRUNC));
    else if (!strcmp(n, "proc-write")) for (long i = 0; i < count; i++) bad |= close(open("/proc/self/comm", O_WRONLY));
    else for (long i = 0; i < count; i++) bad |= close(open("/proc/uptime", O_RDONLY));
    if (bad) return 5;
    printf("%ld\n", count);
    return 0;
}
