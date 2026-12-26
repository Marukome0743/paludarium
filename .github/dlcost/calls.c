/* calls <kind> <n>: the time of n rounds of a kind's calls, in 0.1 us. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/msg.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define OK(x) do { if ((long)(x) < 0) { perror(#x); exit(3); } } while (0)
static char b[65536];
static long now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000l + t.tv_nsec; }
int main(int argc, char **argv) {
    const char *k = argv[1];
    long n = atol(argv[2]), size = 1;
    int p[2], q[2], kind = 0, id = -1;
    pid_t pid = 0;
    struct { long type; char text[8]; } m = {1, ""};
    if (!strcmp(k, "getpid")) kind = 1;
    else if (!strcmp(k, "pipe1") || !strcmp(k, "pipe4k")) { OK(pipe(p)); if (k[4] == '4') size = 4096; }
    else if (!strcmp(k, "unix")) OK(socketpair(AF_UNIX, SOCK_STREAM, 0, p));
    else if (!strcmp(k, "dgram")) OK(socketpair(AF_UNIX, SOCK_DGRAM, 0, p));
    else if (!strcmp(k, "eventfd")) { OK(p[0] = p[1] = eventfd(0, 0)); size = 8; b[0] = 1; }
    else if (!strcmp(k, "file")) { OK(p[0] = open("/m/f", O_RDONLY)); kind = 2; }
    else if (!strcmp(k, "signalfd")) { sigset_t s; sigemptyset(&s); sigaddset(&s, SIGUSR1); sigprocmask(SIG_BLOCK, &s, 0); OK(p[0] = signalfd(-1, &s, 0)); kind = 3; }
    else if (!strcmp(k, "msg")) { OK(id = msgget(IPC_PRIVATE, 0600)); kind = 4; }
    else if (!strcmp(k, "pingpong")) {
        OK(pipe(p)); OK(pipe(q)); OK(pid = fork());
        if (!pid) { close(p[1]); while (read(p[0], b, 1) == 1) OK(write(q[1], b, 1)); _exit(0); }
        kind = 5;
    } else return 9;
    long t = now();
    for (long i = 0; i < n; i++) switch (kind) {
        case 0: OK(write(p[1], b, size)); OK(read(p[0], b, size)); break;
        case 1: syscall(SYS_getpid); break;
        case 2: OK(pread(p[0], b, 64, i & 4095)); break;
        case 3: OK(kill(getpid(), SIGUSR1)); OK(read(p[0], b, 128)); break;
        case 4: OK(msgsnd(id, &m, 8, 0)); OK(msgrcv(id, &m, 8, 0, 0)); break;
        case 5: OK(write(p[1], b, 1)); OK(read(q[0], b, 1)); break;
    }
    t = (now() - t) / 100;
    if (pid) { close(p[1]); waitpid(pid, 0, 0); }
    if (id >= 0) msgctl(id, IPC_RMID, 0);
    printf("%ld\n", t);
}
