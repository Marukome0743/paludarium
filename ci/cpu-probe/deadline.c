/* Probe only: what the kernel admits to SCHED_DEADLINE and says of an
 * offline CPU.
 *   fill <seconds>   children of 1% of a CPU each until one is refused, then
 *                    how many were taken; they stay that long
 *   mask <hex>       the mask, then the policy; then the policy, then the mask
 *   perf <cpu>       perf_event_open of a software clock on the CPU
 *   move <hex>       the CPU a thread of the mask is on, once a second */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/perf_event.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

struct attr {
    uint32_t size, policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime, deadline, period;
};

static int take(uint64_t runtime) {
    struct attr a = {.size = sizeof a, .policy = 6, .runtime = runtime,
                     .deadline = 100000000, .period = 100000000};
    return syscall(SYS_sched_setattr, 0, &a, 0) ? errno : 0;
}
static int pin(unsigned long mask) {
    return syscall(SYS_sched_setaffinity, 0, sizeof mask, &mask) ? errno : 0;
}
static int in_child(int (*work)(unsigned long), unsigned long arg) {
    int status;
    pid_t pid = fork();
    if (!pid) _exit(work(arg));
    waitpid(pid, &status, 0);
    return WEXITSTATUS(status);
}
static int mask_first(unsigned long mask) {
    int e = pin(mask);
    printf("mask %lx: errno %d, ", mask, e);
    printf("then deadline: errno %d\n", take(1000000));
    fflush(stdout);
    return 0;
}
static int policy_first(unsigned long mask) {
    int e = take(1000000);
    printf("deadline: errno %d, ", e);
    printf("then mask %lx: errno %d\n", mask, pin(mask));
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    if (!strcmp(argv[1], "fill")) {
        static pid_t child[4096];
        int taken = 0, refused = 0;
        while (taken < 4096) {
            int ends[2];
            if (pipe(ends)) return 3;
            pid_t pid = fork();
            if (!pid) {
                int e = take(1000000);
                if (write(ends[1], &e, sizeof e) != sizeof e || e) _exit(1);
                for (;;) pause();
            }
            close(ends[1]);
            if (read(ends[0], &refused, sizeof refused) != sizeof refused) refused = -1;
            close(ends[0]);
            if (refused) { waitpid(pid, NULL, 0); break; }
            child[taken++] = pid;
        }
        printf("taken %d of 1%% each, then errno %d\n", taken, refused);
        fflush(stdout);
        sleep((unsigned)atoi(argv[2]));
        for (int i = 0; i < taken; i++) kill(child[i], SIGKILL);
        while (wait(NULL) > 0) continue;
    } else if (!strcmp(argv[1], "mask")) {
        unsigned long mask = strtoul(argv[2], NULL, 16);
        in_child(mask_first, mask);
        in_child(policy_first, mask);
    } else if (!strcmp(argv[1], "perf")) {
        struct perf_event_attr a = {.type = PERF_TYPE_SOFTWARE, .size = sizeof a,
                                    .config = PERF_COUNT_SW_CPU_CLOCK};
        long fd = syscall(SYS_perf_event_open, &a, -1, atoi(argv[2]), -1, 0);
        printf("perf on cpu %s: %s%d\n", argv[2], fd < 0 ? "errno " : "ok ", fd < 0 ? errno : 0);
    } else {
        printf("pin: errno %d\n", pin(strtoul(argv[2], NULL, 16)));
        for (int i = 0; i < 6; i++) {
            printf("on cpu %d\n", sched_getcpu());
            fflush(stdout);
            sleep(1);
        }
    }
    return 0;
}
