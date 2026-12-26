/* Trial: how long a signal takes, in ns, by how it is sent and taken. */
#define _GNU_SOURCE
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
static volatile int got;
static int other;
static void handled(int n) { (void)n; got++; }
static void *sleeps(void *x) {
    __atomic_store_n(&other, (int)syscall(SYS_gettid), __ATOMIC_SEQ_CST);
    for (;;) pause();
    return x;
}
int main(int count, char **args) {
    const char *how = count > 1 ? args[1] : "";
    int many = count > 2 ? atoi(args[2]) : 1, pid = getpid();
    struct timespec a, b, none = {0, 0};
    sigset_t only;
    sigemptyset(&only);
    sigaddset(&only, SIGUSR1);
    signal(SIGUSR1, handled);
    if (!strcmp(how, "ignored")) signal(SIGUSR1, SIG_IGN);
    if (!strcmp(how, "blocked")) sigprocmask(SIG_BLOCK, &only, NULL);
    if (!strcmp(how, "other")) {
        pthread_t thread;
        pthread_create(&thread, NULL, sleeps, NULL);
        while (!__atomic_load_n(&other, __ATOMIC_SEQ_CST)) usleep(50);
    }
    struct sigevent event = {.sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGUSR1};
    timer_t timer = 0;
    if (!strcmp(how, "timer") && timer_create(CLOCK_MONOTONIC, &event, &timer)) return 5;
    if (!strcmp(how, "itimer")) signal(SIGALRM, handled);
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < many; i++) {
        if (!strcmp(how, "kill") || !strcmp(how, "ignored")) kill(pid, SIGUSR1);
        else if (!strcmp(how, "tgkill")) syscall(SYS_tgkill, pid, pid, SIGUSR1);
        else if (!strcmp(how, "blocked")) {
            kill(pid, SIGUSR1);
            if (sigtimedwait(&only, NULL, &none) != SIGUSR1) return 3;
            got++;
        } else if (!strcmp(how, "masks")) {
            sigprocmask(SIG_BLOCK, &only, NULL);
            sigprocmask(SIG_UNBLOCK, &only, NULL);
            got++;
        } else if (!strcmp(how, "ppoll")) {
            if (ppoll(NULL, 0, &none, &only)) return 6;
            got++;
        } else if (!strcmp(how, "other")) {
            int before = got;
            syscall(SYS_tgkill, pid, other, SIGUSR1);
            while (got == before) __builtin_ia32_pause();
        } else if (!strcmp(how, "timer") || !strcmp(how, "itimer")) {
            int before = got;
            struct itimerspec past = {.it_value = {.tv_nsec = 1}};
            struct itimerval soon = {{0, 0}, {0, 1}};
            if (how[0] == 't') timer_settime(timer, TIMER_ABSTIME, &past, NULL);
            else setitimer(ITIMER_REAL, &soon, NULL);
            while (got == before) syscall(SYS_getppid);
        } else if (!strcmp(how, "plain")) {
            got++;
            syscall(SYS_getppid);
        } else return 2;
    }
    clock_gettime(CLOCK_MONOTONIC, &b);
    if (strcmp(how, "ignored") && got != many) return 4;
    printf("%.1f\n", ((b.tv_sec - a.tv_sec) * 1e9 + b.tv_nsec - a.tv_nsec) / many);
    return 0;
}
