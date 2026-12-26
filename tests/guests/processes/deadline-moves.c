/* When a blocked call of a deadline task moves what it waits for, compared
   with Linux. The task has 10 ms of CPU time in a deadline of 20 of each
   period of 120 ms. A first event starts its period; a second one, 28 ms on, is
   past its deadline, so the task runs only as its next period starts, some 90 ms
   later: time for a slow machine to take all that a file holds. Each row tells,
   by another process and without taking it, whether what the task waits for is
   still there just after the second event, in which period the call was over,
   and what it gave. As deadline-moves-later, the second event comes 150 ms on,
   after that period has come: the task still waits then, and runs at once. Runs
   as root, to make deadline tasks. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/fanotify.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/msg.h>
#include <sys/prctl.h>
#include <sys/sem.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define FULL 4096
#define MOST 0xfffffffffffffffeULL
static char buffer[FULL];
/* The two ends, a third descriptor where a row needs one, and an ID. */
static int in, out, other, id;
static pid_t task;
/* When each call was over; -1 before, as the tests' clock starts at 0. */
static volatile int64_t *over;
/* The error of the call last over, and how much was filled, both shared. */
static volatile int *gave, *filled;
/* Which event of its row it is. */
static int nth;
/* The row under way. */
static const char *doing = "none";

/* Rows left out would be alike on both sides: the guest says so and fails. */
static void cut(const char *what, int line) {
    dprintf(2, "cut short: %s, line %d: %s\n", what, line, strerror(errno));
    _exit(1);
}
#define NEED(ok) do { if (!(ok)) cut(#ok, __LINE__); } while (0)
static void late(int signal) {
    static const char said[] = "cut short: out of time in ";
    if (write(2, said, sizeof said - 1) + write(2, doing, strlen(doing)) + write(2, "\n", 1)) _exit(signal);
    _exit(signal);
}
static int64_t at(clockid_t clock) {
    struct timespec t;
    clock_gettime(clock, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}
static int64_t now(void) { return at(CLOCK_MONOTONIC); }
static void sleep_until(int64_t when) {
    struct timespec t = {when / 1000000000, when % 1000000000};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR);
}
static int there(int fd, int events) {
    struct pollfd one = {fd, events, 0};
    NEED(poll(&one, 1, 0) >= 0);
    return !!(one.revents & events);
}
static int bytes(int fd) {
    int n = -1;
    NEED(!ioctl(fd, FIONREAD, &n));
    return n;
}

/* Each kind: what makes its ends, the call that blocks, the event that ends the
   block, and how much is there to see. */
static void pipes(void) {
    int p[2];
    NEED(!pipe(p));
    in = p[0], out = p[1];
}
static void full_pipe(void) {
    pipes();
    NEED(fcntl(out, F_SETPIPE_SZ, FULL) == FULL && write(out, buffer, FULL) == FULL);
}
/* A call that a signal may end. */
static void gives(long result) { *gave = result < 0 ? errno : 0; }
static void call_read_one(void) { gives(read(in, buffer, 1)); }
static void call_read(void) { NEED(read(in, buffer, FULL) > 0); }
static void call_write(void) { NEED(write(out, buffer, FULL) == FULL); }
static void give_byte(void) { NEED(write(out, "x", 1) == 1); }
static void take_all(void) { NEED(read(in, buffer, FULL) == FULL); }
static int see_in(void) { return there(in, POLLIN); }
static int see_bytes(void) { return bytes(in); }

static void splices(void) {
    int p[2];
    pipes();
    NEED(!pipe(p) && (other = open("/dev/null", O_WRONLY)) >= 0);
}
static void call_splice(void) { NEED(splice(in, NULL, other, NULL, FULL, 0) == 1); }
static void call_tee(void) {
    char c;
    NEED(tee(in, other, FULL, 0) == 1 && read(in, &c, 1) == 1);
}
static void tees(void) {
    int p[2];
    pipes();
    NEED(!pipe(p));
    other = p[1];
}

/* Between two pipes, with bytes in the first and no room in the second. */
static int source;
static void no_room(void) {
    int p[2];
    full_pipe();
    NEED(!pipe(p) && write(p[1], buffer, FULL) == FULL && write(p[1], buffer, FULL) == FULL);
    source = p[0];
}
static void call_tee_on(void) { NEED(tee(source, out, FULL, 0) == FULL); }
static void call_splice_on(void) { NEED(splice(source, NULL, out, NULL, FULL, 0) == FULL); }

static void stream(void) {
    int s[2];
    NEED(!socketpair(AF_UNIX, SOCK_STREAM, 0, s));
    in = s[0], out = s[1];
}
static void datagram(void) {
    int s[2];
    NEED(!socketpair(AF_UNIX, SOCK_DGRAM, 0, s));
    in = s[0], out = s[1];
}
static void call_receive(void) { NEED(recv(in, buffer, FULL, 0) == 1); }
/* The second time an urgent byte is there all along, which a peek passes over. */
static void call_peek(void) {
    static int calls;
    if (calls++) NEED(send(out, "o", 1, MSG_OOB) == 1);
    NEED(recv(in, buffer, FULL, MSG_PEEK) > 0 && recv(in, buffer, FULL, 0) > 0);
}
/* The second time the other end closes with a byte unread, an error that goes
   to the first who asks for it. */
static void call_receive_reset(void) {
    static int calls;
    if (!calls++) close(out);
    else NEED(send(in, "u", 1, 0) == 1);
    gives(recv(in, buffer, FULL, 0));
}
/* The bytes a read would give, without the urgent one. */
static int see_data(void) {
    ssize_t n = recv(in, buffer, FULL, MSG_PEEK | MSG_DONTWAIT);
    NEED(n >= 0 || errno == EAGAIN);
    return n < 0 ? 0 : n;
}
static void give_or_close(void) {
    if (nth == 1) NEED(write(out, "x", 1) == 1);
    else close(out);
}
static int see_error(void) {
    int error = 0;
    socklen_t size = sizeof error;
    NEED(!getsockopt(in, SOL_SOCKET, SO_ERROR, &error, &size));
    return error;
}

static struct sockaddr_in local = {.sin_family = AF_INET};
static void listens(void) {
    socklen_t size = sizeof local;
    local.sin_port = 0;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    NEED((in = socket(AF_INET, SOCK_STREAM, 0)) >= 0 && !bind(in, (void *)&local, sizeof local));
    NEED(!listen(in, 5) && !getsockname(in, (void *)&local, &size));
}
static void call_accept(void) {
    int fd = accept(in, NULL, NULL);
    NEED(fd >= 0);
    close(fd);
}
static void connects(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    NEED(fd >= 0 && !connect(fd, (void *)&local, sizeof local));
}
static void tcp(void) {
    listens();
    int listener = in, one = 1;
    NEED((out = socket(AF_INET, SOCK_STREAM, 0)) >= 0 && !connect(out, (void *)&local, sizeof local));
    NEED((in = accept(listener, NULL, NULL)) >= 0 && !setsockopt(out, IPPROTO_TCP, 1, &one, sizeof one));
    close(listener);
}
static void udp(void) {
    socklen_t size = sizeof local;
    local.sin_port = 0;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    NEED((in = socket(AF_INET, SOCK_DGRAM, 0)) >= 0 && !bind(in, (void *)&local, sizeof local));
    NEED(!getsockname(in, (void *)&local, &size));
    NEED((out = socket(AF_INET, SOCK_DGRAM, 0)) >= 0 && !connect(out, (void *)&local, sizeof local));
}

/* Fills the other end before the task starts: what it writes then blocks until
   all of it is taken. Its first call only starts its period, by a pipe. Some
   files take more a little later, as what they have moves on, TCP once an
   acknowledgement put off by 40 ms comes. */
static int first[2];
static void fill_up(void) {
    int flags = fcntl(out, F_GETFL), all = 0;
    ssize_t n;
    NEED(!pipe(first) && !fcntl(out, F_SETFL, flags | O_NONBLOCK));
    for (int idle = 0; idle < 40; idle++, usleep(2000))
        while ((n = write(out, buffer, FULL)) > 0 || (n = write(out, buffer, 1)) > 0) all += n, idle = 0;
    NEED(errno == EAGAIN && all && !fcntl(out, F_SETFL, flags));
    *filled = all;
}
static void call_full(void) {
    static int calls;
    if (!calls++) NEED(read(first[0], buffer, 1) == 1);
    else NEED(write(out, buffer, 1) == 1);
}
static void empty(void) {
    if (nth == 1) {
        NEED(write(first[1], "x", 1) == 1);
        return;
    }
    for (int left = *filled; left > 0;) {
        ssize_t n = read(in, buffer, left < FULL ? left : FULL);
        NEED(n > 0);
        left -= n;
    }
}
static void full_tcp(void) {
    int small = 4096;
    tcp();
    NEED(!setsockopt(out, SOL_SOCKET, SO_SNDBUF, &small, sizeof small));
    fill_up();
}
/* linux/netlink.h's, which the guests are built without. */
#define NETLINK_ROUTE 0
struct nl_address {
    unsigned short family, pad;
    unsigned pid, groups;
};
static void full_netlink(void) {
    struct nl_address name = {.family = AF_NETLINK};
    socklen_t size = sizeof name;
    NEED((in = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE)) >= 0 && !bind(in, (void *)&name, size));
    NEED((out = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE)) >= 0);
    NEED(!getsockname(in, (void *)&name, &size) && !connect(out, (void *)&name, sizeof name));
    fill_up();
}
static void full_stream(void) {
    stream();
    fill_up();
}

/* A listener with room for one, which waits there. */
static struct sockaddr_un place = {.sun_family = AF_UNIX};
static void call_connect(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    NEED(fd >= 0 && !connect(fd, (void *)&place, sizeof place));
}
static void full_listener(void) {
    snprintf(place.sun_path + 1, sizeof place.sun_path - 1, "deadline-moves-%d", (int)getpid());
    NEED((in = socket(AF_UNIX, SOCK_STREAM, 0)) >= 0 && !bind(in, (void *)&place, sizeof place));
    NEED(!listen(in, 0));
    call_connect();
}
static void unix_listener(void) {
    full_listener();
    call_accept();
}

static void counter(void) { NEED((in = out = eventfd(0, 0)) >= 0); }
static void call_count(void) {
    uint64_t n;
    NEED(read(in, &n, sizeof n) == sizeof n);
}
static void count(void) {
    uint64_t n = 1;
    NEED(write(out, &n, sizeof n) == sizeof n);
}
static void full_counter(void) {
    uint64_t n = MOST;
    counter();
    NEED(write(out, &n, sizeof n) == sizeof n);
}
static void call_fill(void) {
    uint64_t n = MOST;
    NEED(write(out, &n, sizeof n) == sizeof n);
}
/* A counter at 1 can be written, but not with the most. */
static void counter_at_one(void) {
    counter();
    count();
}
static void call_most(void) {
    call_fill();
    call_count();
    count();
}
static void timers(void) { NEED((in = timerfd_create(CLOCK_MONOTONIC, 0)) >= 0); }
static void expire(void) {
    struct itimerspec soon = {.it_value = {0, 1}};
    NEED(!timerfd_settime(in, 0, &soon, NULL));
    /* The tests' clock moves only as something sleeps, and the emulator's
       reader looks every 10 ms: short sleeps, for it to have its turn. */
    for (int i = 0; i < 6; i++) usleep(2000);
}
static void watch(void) {
    char path[] = "/dev/shm/deadline-moves-XXXXXX";
    NEED((in = inotify_init()) >= 0 && (out = mkstemp(path)) >= 0);
    int marked = inotify_add_watch(in, path, IN_MODIFY) >= 0;
    NEED(!unlink(path) && marked);
}
static void watch_mark(void) {
    char path[] = "/dev/shm/deadline-moves-XXXXXX";
    NEED((in = fanotify_init(FAN_CLASS_NOTIF, O_RDONLY)) >= 0 && (out = mkstemp(path)) >= 0);
    int marked = !fanotify_mark(in, FAN_MARK_ADD, FAN_MODIFY, AT_FDCWD, path);
    NEED(!unlink(path) && marked);
}
static void signals(void) {
    sigset_t one;
    sigemptyset(&one);
    sigaddset(&one, SIGUSR1);
    NEED(!sigprocmask(SIG_BLOCK, &one, NULL) && (in = signalfd(-1, &one, 0)) >= 0);
}
static void send_signal(void) { NEED(!kill(task, SIGUSR1)); }
/* A poll would tell the signals of the process that asks. */
static int see_signal(void) {
    char path[32], status[4096], *line;
    snprintf(path, sizeof path, "/proc/%d/status", (int)task);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = read(fd, status, sizeof status - 1);
    close(fd);
    NEED(n > 0);
    status[n] = 0;
    NEED((line = strstr(status, "ShdPnd:")));
    return !!strtoull(line + 7, NULL, 16);
}
/* Signals that come one after another as the task waits for its period. The
   call gives the number of the one it read. A thread of the task that is no
   deadline task has its timer: it goes off, and is set again at once. */
static int ask[2], answer[2];
static timer_t alarm_timer;
static int shared_pending(void) {
    sigset_t set;
    NEED(!sigpending(&set));
    return sigismember(&set, SIGALRM);
}
static void *set_again(void *unused) {
    struct itimerspec past = {.it_value = {0, 1}}, far = {.it_value = {3600, 0}};
    char c;
    for (;;) {
        NEED(read(ask[0], &c, 1) == 1 && !timer_settime(alarm_timer, TIMER_ABSTIME, &past, NULL));
        int64_t until = now() + 20000000;
        while (!shared_pending() && now() < until) sched_yield();
        c = shared_pending() ? 'p' : 'n';
        NEED(!timer_settime(alarm_timer, 0, &far, NULL) && write(answer[1], &c, 1) == 1);
    }
    return unused;
}
static void three_signals(void) {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigaddset(&set, SIGALRM);
    sigaddset(&set, SIGTERM);
    NEED(!sigprocmask(SIG_BLOCK, &set, NULL) && (in = signalfd(-1, &set, 0)) >= 0);
    NEED(!pipe(ask) && !pipe(answer));
}
static void call_which(void) {
    static int calls;
    struct signalfd_siginfo one;
    if (!calls++) {
        pthread_t thread;
        NEED(!timer_create(CLOCK_MONOTONIC, NULL, &alarm_timer));
        NEED(!pthread_create(&thread, NULL, set_again, NULL));
    }
    NEED(read(in, &one, sizeof one) == sizeof one);
    *gave = (int)one.ssi_signo;
}
static void caught(int signal) { (void)signal; }
/* A signal of the calling task's own timer comes after the second event and
   before its next period. */
static void alarm_between(void) {
    const struct sigaction action = {.sa_handler = caught};
    const struct itimerval once = {{0, 0}, {0, 70000}};
    NEED(!sigaction(SIGALRM, &action, NULL) && !setitimer(ITIMER_REAL, &once, NULL));
}
static void call_which_alarm(void) {
    static int calls;
    struct signalfd_siginfo one;
    if (calls++) alarm_between();
    NEED(read(in, &one, sizeof one) == sizeof one);
    *gave = (int)one.ssi_signo;
}
static void send_term(void) { NEED(!kill(task, SIGTERM)); }
/* Without a yield, which on a busy machine gives up milliseconds each time. */
static void a_little(int ms) {
    int64_t spin = at(CLOCK_THREAD_CPUTIME_ID) + ms * 1000000;
    while (at(CLOCK_THREAD_CPUTIME_ID) < spin);
}
static void old_alarm(void) {
    char c;
    NEED(write(ask[1], "x", 1) == 1 && read(answer[0], &c, 1) == 1);
    if (c != 'p') printf("(the timer's signal was gone) ");
    a_little(1);
}
static void one_then_lower(void) {
    NEED(!kill(task, SIGTERM));
    if (nth < 2) return;
    a_little(1);
    NEED(!kill(task, SIGALRM));
}
static void one_then_higher(void) {
    if (nth < 2) one_then_lower();
    else {
        NEED(!kill(task, SIGALRM));
        a_little(1);
        NEED(!kill(task, SIGTERM));
    }
}
static void old_then_one(void) {
    if (nth > 1) old_alarm();
    NEED(!kill(task, SIGTERM));
}
static void old_then_lower(void) {
    if (nth > 1) old_alarm();
    one_then_lower();
}
static void old_then_same(void) {
    if (nth > 1) old_alarm();
    NEED(!kill(task, nth > 1 ? SIGALRM : SIGTERM));
}
static void old_alone(void) {
    if (nth < 2) one_then_lower();
    else old_alarm();
}
/* The set of what waits for the process. */
static int see_signals(void) {
    char path[32], status[4096], *line;
    snprintf(path, sizeof path, "/proc/%d/status", (int)task);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = read(fd, status, sizeof status - 1);
    close(fd);
    NEED(n > 0);
    status[n] = 0;
    NEED((line = strstr(status, "ShdPnd:")));
    return (int)strtoull(line + 7, NULL, 16);
}
static void terminal(void) {
    int no = 0;
    struct termios raw;
    NEED((out = open("/dev/ptmx", O_RDWR | O_NOCTTY)) >= 0 && !ioctl(out, TIOCSPTLCK, &no));
    NEED((in = ioctl(out, TIOCGPTPEER, O_RDWR | O_NOCTTY)) >= 0 && !tcgetattr(in, &raw));
    cfmakeraw(&raw);
    NEED(!tcsetattr(in, TCSANOW, &raw));
}

static void terminal_of_four(void) {
    struct termios raw;
    terminal();
    NEED(!tcgetattr(in, &raw));
    raw.c_cc[VMIN] = 4;
    NEED(!tcsetattr(in, TCSANOW, &raw));
}
static void full_terminal(void) {
    terminal();
    int slave = in;
    in = out, out = slave;
    fill_up();
}
static void full_master(void) {
    terminal();
    fill_up();
}

static void interrupt(void) {
    if (nth > 1) NEED(!kill(task, SIGUSR2));
}

struct message { long type; char text[1]; };
static void messages(void) { NEED((id = msgget(IPC_PRIVATE, 0600)) >= 0); }
static void call_msgrcv(void) {
    struct message m;
    NEED(msgrcv(id, &m, 1, 0, 0) == 1);
}
static void send_message(void) {
    struct message m = {1, {'x'}};
    NEED(!msgsnd(id, &m, 1, IPC_NOWAIT));
}
static int see_messages(void) {
    struct msqid_ds now_there;
    NEED(!msgctl(id, IPC_STAT, &now_there));
    return (int)now_there.msg_qnum;
}
static void full_messages(void) {
    struct msqid_ds small;
    messages();
    NEED(!msgctl(id, IPC_STAT, &small));
    small.msg_qbytes = 1;
    NEED(!msgctl(id, IPC_SET, &small));
    send_message();
}
static void call_msgsnd(void) {
    struct message m = {1, {'x'}};
    NEED(!msgsnd(id, &m, 1, 0));
}
static void take_message(void) {
    struct message m;
    NEED(msgrcv(id, &m, 1, 0, IPC_NOWAIT) == 1);
}
static void call_msgsnd_ended(void) {
    struct message m = {1, {'x'}};
    gives(msgsnd(id, &m, 1, 0));
}
static void call_msgsnd_alarm(void) {
    static int calls;
    if (calls++) alarm_between();
    call_msgsnd_ended();
}
static void signal_and_removal(void) {
    if (nth == 1) {
        take_message();
        return;
    }
    interrupt();
    a_little(1);
    NEED(!msgctl(id, IPC_RMID, NULL));
}
static void message_and_signal(void) {
    take_message();
    interrupt();
}
static void message_and_removal(void) {
    take_message();
    if (nth > 1) NEED(!msgctl(id, IPC_RMID, NULL));
}
static void message_and_both(void) {
    message_and_signal();
    if (nth > 1) NEED(!msgctl(id, IPC_RMID, NULL));
}
static int see_if_any(void) {
    struct msqid_ds now_there;
    return msgctl(id, IPC_STAT, &now_there) ? -1 : (int)now_there.msg_qnum;
}
static void no_messages(void) { msgctl(id, IPC_RMID, NULL); }

static void semaphore(void) { NEED((id = semget(IPC_PRIVATE, 1, 0600)) >= 0); }
static void call_semop(void) {
    struct sembuf down = {0, -1, 0};
    NEED(!semop(id, &down, 1));
}
static void raise_semaphore(void) {
    struct sembuf up = {0, 1, 0};
    NEED(!semop(id, &up, 1));
}
static int see_semaphore(void) {
    int value = semctl(id, 0, GETVAL);
    NEED(value >= 0);
    return value;
}
static void no_semaphore(void) { semctl(id, 0, IPC_RMID); }

static void queue(void) {
    struct mq_attr one = {.mq_maxmsg = 1, .mq_msgsize = 1};
    char name[32];
    snprintf(name, sizeof name, "/deadline-moves-%d", (int)getpid());
    NEED((in = out = mq_open(name, O_RDWR | O_CREAT | O_EXCL, 0600, &one)) >= 0);
    mq_unlink(name);
}
static void call_mq_receive(void) { NEED(mq_receive(in, buffer, FULL, NULL) == 1); }
static void mq_give(void) { NEED(!mq_send(out, "x", 1, 0)); }
static int see_queue(void) {
    struct mq_attr there_now;
    NEED(!mq_getattr(in, &there_now));
    return (int)there_now.mq_curmsgs;
}
static void full_queue(void) {
    queue();
    mq_give();
}

static const struct kind {
    const char *name;
    void (*make)(void), (*call)(void), (*event)(void);
    int (*see)(void);
    void (*end)(void);
    /* Tells something only of a task that waits for its period: one that runs
       at once reads the alarm before it is old, or after. */
    int early_only;
} kinds[] = {
    {"pipe read", pipes, call_read, give_byte, see_bytes, NULL},
    {"pipe write", full_pipe, call_write, take_all, see_bytes, NULL},
    {"splice from a pipe", splices, call_splice, give_byte, see_bytes, NULL},
    {"tee, then read", tees, call_tee, give_byte, see_bytes, NULL},
    {"tee into a full pipe", no_room, call_tee_on, take_all, see_bytes, NULL},
    {"splice into a full pipe", no_room, call_splice_on, take_all, see_bytes, NULL},
    {"unix stream recv", stream, call_receive, give_byte, see_in, NULL},
    {"unix stream read", stream, call_read, give_byte, see_in, NULL},
    {"unix peek past an urgent byte", stream, call_peek, give_byte, see_data, NULL},
    {"unix stream recv, an error", stream, call_receive_reset, give_or_close, see_error, NULL},
    {"unix datagram recv", datagram, call_receive, give_byte, see_in, NULL},
    {"TCP recv", tcp, call_receive, give_byte, see_in, NULL},
    {"TCP peek past an urgent byte", tcp, call_peek, give_byte, see_data, NULL},
    {"TCP accept", listens, call_accept, connects, see_in, NULL},
    {"UDP recv", udp, call_receive, give_byte, see_in, NULL},
    {"eventfd read", counter, call_count, count, see_in, NULL},
    {"eventfd write", full_counter, call_fill, call_count, see_in, NULL},
    {"timerfd read", timers, call_count, expire, see_in, NULL},
    {"inotify read", watch, call_read, give_byte, see_in, NULL},
    {"fanotify read", watch_mark, call_read, give_byte, see_in, NULL},
    {"signalfd read", signals, call_read, send_signal, see_signal, NULL},
    {"signalfd, a lower signal after", three_signals, call_which, one_then_lower, see_signals, NULL},
    {"signalfd, a higher signal after", three_signals, call_which, one_then_higher, see_signals, NULL},
    {"signalfd, an old alarm, a signal", three_signals, call_which, old_then_one, see_signals, NULL, 1},
    {"signalfd, an old alarm, a signal, a lower", three_signals, call_which, old_then_lower, see_signals, NULL, 1},
    {"signalfd, an old alarm, an alarm", three_signals, call_which, old_then_same, see_signals, NULL, 1},
    {"signalfd, an old alarm", three_signals, call_which, old_alone, see_signals, NULL, 1},
    {"signalfd, a signal, then an alarm due", three_signals, call_which_alarm, send_term, see_signals, NULL, 1},
    {"terminal read", terminal, call_read, give_byte, see_in, NULL},
    {"unix accept", unix_listener, call_accept, call_connect, see_in, NULL},
    {"unix connect", full_listener, call_connect, call_accept, see_in, NULL},
    {"unix stream write", full_stream, call_full, empty, see_in, NULL},
    {"netlink write", full_netlink, call_full, empty, see_in, NULL},
    {"TCP write", full_tcp, call_full, empty, see_in, NULL},
    {"eventfd write of the most, at 1", counter_at_one, call_most, call_count, see_in, NULL},
    {"terminal read of 1, VMIN 4", terminal_of_four, call_read_one, give_byte, see_bytes, NULL},
    {"terminal write", full_terminal, call_full, empty, see_in, NULL},
    {"master write", full_master, call_full, empty, see_in, NULL},
    {"msgsnd, then a signal", full_messages, call_msgsnd_ended, message_and_signal, see_if_any, no_messages},
    {"msgsnd, then no queue", full_messages, call_msgsnd_ended, message_and_removal, see_if_any, no_messages},
    {"msgsnd, then a signal and no queue", full_messages, call_msgsnd_ended, message_and_both, see_if_any, no_messages},
    {"msgsnd, a signal, then no queue", full_messages, call_msgsnd_ended, signal_and_removal, see_if_any, no_messages},
    {"msgsnd, then an alarm due", full_messages, call_msgsnd_alarm, take_message, see_if_any, no_messages, 1},
    {"msgrcv", messages, call_msgrcv, send_message, see_messages, no_messages},
    {"msgsnd", full_messages, call_msgsnd, take_message, see_messages, no_messages},
    {"semop", semaphore, call_semop, raise_semaphore, see_semaphore, no_semaphore},
    {"mq_receive", queue, call_mq_receive, mq_give, see_queue, NULL},
    {"mq_send", full_queue, mq_give, call_mq_receive, see_queue, NULL},
};

#define PERIOD 120000000
static int set_deadline(pid_t pid) {
    struct {
        uint32_t size, policy;
        uint64_t flags;
        int32_t nice;
        uint32_t priority;
        uint64_t runtime, deadline, period;
    } attr = {.size = 48, .policy = 6, .runtime = 10000000, .deadline = 20000000, .period = PERIOD};
    return !syscall(SYS_sched_setattr, pid, &attr, 0);
}
/* Returns once it sleeps. */
static void sleeps(pid_t pid) {
    char path[32], stat[256];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    for (;; sched_yield()) {
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        ssize_t n = read(fd, stat, sizeof stat - 1);
        close(fd);
        NEED(n > 0);
        stat[n] = 0;
        NEED(!strstr(stat, ") Z "));
        if (strstr(stat, ") S ")) return;
    }
}

/* A call over later than this after what ends it, or not at all, may be a
   machine that stood still: the row is measured again, twice at most. */
#define LONG 45000000
/* One row, in a process of its own, measured `tries` times before: whether this
   machine ran it too late to tell, and it is to be measured again. */
static int row(const struct kind *kind, int beyond, int tries, int last) {
    struct sigaction action = {.sa_handler = caught};
    NEED(!sigaction(SIGUSR2, &action, NULL));
    kind->make();
    *gave = nth = 0;
    over[0] = over[1] = -1;
    pid_t pid = fork();
    NEED(pid >= 0);
    if (!pid) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        for (int i = 0; i < 2; i++) {
            kind->call();
            over[i] = now();
        }
        for (;;) pause();
    }
    task = pid;
    sleeps(pid);
    NEED(set_deadline(pid));
    nth++;
    /* The period starts as the task wakes: past this, and before `over[0]`,
       which a slow machine has it write many milliseconds later. */
    int64_t began = now();
    kind->event();
    while (over[0] < 0) {
        NEED(!waitpid(pid, NULL, WNOHANG));
        usleep(500);
    }
    sleeps(pid);
    int64_t start = over[0];
    int early = kind->see();
    nth++;
    if (beyond) {
        sleep_until(start + PERIOD + 30000000);
        int64_t event = now();
        int waits = over[1] < 0;
        kind->event();
        /* From its end: a slow machine takes long to empty a file. */
        int64_t ended = now();
        for (int i = 0; i < 60 && over[1] < 0; i++) usleep(2000);
        int64_t took = over[1] - ended;
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        if (kind->end) kind->end();
        if (event - start > PERIOD + 40000000 || (took > 20000000 && took < LONG)) {
            if (last) cut("an event soon after the period", __LINE__);
            return 1;
        }
        if ((over[1] < 0 || took >= LONG) && tries < 2 && !last) return 1;
        printf("%s, a period later: waits=%d", kind->name, waits);
        printf(" %s\n", over[1] < 0 ? "not over" : took < LONG ? "over at once" : "over later");
        fflush(stdout);
        return 0;
    }
    sleep_until(start + 28000000);
    int64_t event = now();
    /* Or the row would tell nothing of a call that waited. */
    int waits = over[1] < 0;
    kind->event();
    /* Time to move it, without a sleep: one on the tests' virtual clock would
       race with the task's own to its next period. */
    a_little(3);
    int seen = kind->see();
    int64_t looked = now();
    sleep_until(start + PERIOD + 1000000);
    for (int i = 0; i < 30 && over[1] < 0; i++) usleep(2000);
    int64_t done = over[1];
    int after = kind->see();
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    if (kind->end) kind->end();
    /* The next period starts no sooner than this. What was seen before was
       seen in the first one, and a call over before was over in it. */
    int64_t next = began + PERIOD;
    /* An event late in the period may come after a task's own alarm. */
    if (looked >= next || event - start > 50000000) {
        if (last) cut("a look before the next period", __LINE__);
        return 1;
    }
    if ((done < 0 || done > next + LONG) && tries < 2 && !last) return 1;
    printf("%s: waits=%d before=%d", kind->name, waits, early);
    printf(" just after=%d at the end=%d", seen, after);
    printf(" gave=%d", *gave);
    printf(" %s\n", done < 0 ? "not over" : done < next ? "over before its next period" : "over in its next period");
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv) {
    int later = argc > 1 && !strcmp(argv[1], "deadline-moves-later");
    signal(SIGALRM, late);
    /* Sooner than the harness ends a run, which tells no row. */
    alarm(25);
    /* The connections are on the loopback of a network namespace of its own, and
       the queues and semaphores of a row cut short go with that of the IPC. */
    struct ifreq lo = {.ifr_name = "lo", .ifr_flags = IFF_UP};
    int up;
    NEED(!unshare(CLONE_NEWNET | CLONE_NEWIPC) && (up = socket(AF_INET, SOCK_DGRAM, 0)) >= 0);
    NEED(!ioctl(up, SIOCSIFFLAGS, &lo) && !close(up));
    over = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    NEED(over != MAP_FAILED);
    gave = (volatile int *)(over + 2), filled = gave + 1;
    int again = 60;
    size_t rows = sizeof kinds / sizeof *kinds;
    for (size_t i = 0; i < rows; i++)
        for (int tries = 0; !later || !kinds[i].early_only; tries++) {
            fflush(stdout);
            int status, last = again-- <= 0;
            doing = kinds[i].name;
            pid_t pid = fork();
            NEED(pid >= 0);
            if (!pid) {
                prctl(PR_SET_PDEATHSIG, SIGKILL);
                _exit(row(&kinds[i], later, tries, last) ? 2 : 0);
            }
            NEED(waitpid(pid, &status, 0) == pid);
            NEED(WIFEXITED(status) && WEXITSTATUS(status) != 1);
            if (!WEXITSTATUS(status)) {
                again++;
                break;
            }
        }
    printf("the end\n");
    return 0;
}
