/* Probe only. One question to the kernel for each run, one line of answer:
 *   affinity get <pid>            the mask's size and words
 *   affinity set <pid> <hex>      sched_setaffinity's answer, then the mask
 *   affinity iowq <hex> [bytes]   IORING_REGISTER_IOWQ_AFF's answer
 *   affinity workers              IORING_REGISTER_IOWQ_MAX_WORKERS' defaults
 *   affinity conf                 sysconf's two counts, and getcpu */
#define _GNU_SOURCE
#include <errno.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static long answer(long n) { return n < 0 ? -errno : n; }

static void show(int pid) {
    uint64_t words[128] = {0};
    long n = answer(syscall(SYS_sched_getaffinity, pid, sizeof words, words));
    printf("get %ld", n);
    for (long i = 0; i < n / 8 && i < 2; i++) printf(" %llx", (unsigned long long)words[i]);
    puts("");
}

static int ring(void) {
    uint32_t params[30] = {0};
    return (int)answer(syscall(SYS_io_uring_setup, 8, params));
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "";
    if (!strcmp(what, "get")) {
        show(atoi(argv[2]));
    } else if (!strcmp(what, "set")) {
        uint64_t mask[16] = {strtoull(argv[3], NULL, 16)};
        int pid = atoi(argv[2]);
        printf("set %ld ", answer(syscall(SYS_sched_setaffinity, pid, sizeof mask, mask)));
        show(pid);
    } else if (!strcmp(what, "iowq")) {
        uint64_t mask[128] = {strtoull(argv[2], NULL, 16)};
        long bytes = argc > 3 ? atol(argv[3]) : 8;
        int fd = ring();
        printf("ring %s iowq-aff %ld\n", fd < 0 ? "none" : "ok",
               answer(syscall(SYS_io_uring_register, fd, 17, mask, bytes)));
    } else if (!strcmp(what, "workers")) {
        uint32_t limits[2] = {0, 0};
        int fd = (int)answer(syscall(SYS_io_uring_setup, 4096, (uint32_t[30]){0}));
        long n = answer(syscall(SYS_io_uring_register, fd, 19, limits, 2));
        printf("workers %ld bound %u unbound %u\n", n, limits[0], limits[1]);
    } else {
        unsigned cpu = 0, node = 0;
        syscall(SYS_getcpu, &cpu, &node, NULL);
        printf("conf %ld onln %ld cpu %u node %u\n", sysconf(_SC_NPROCESSORS_CONF),
               sysconf(_SC_NPROCESSORS_ONLN), cpu, node);
    }
    return 0;
}
