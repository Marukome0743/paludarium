/* What the calls that make, remove or move a name answer when a directory
   on the way to it may not be searched: the way is asked first, whatever
   is behind it. */
#define _GNU_SOURCE
/* The errors asked for. */
#include <errno.h>
/* The flags of the opens. */
#include <fcntl.h>
/* A queue that is there. */
#include <mqueue.h>
/* Output, and names put together. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* A socket and its name. */
#include <sys/socket.h>
/* mkdir and mknod. */
#include <sys/stat.h>
#include <sys/un.h>
/* renameat2, which the C library may not wrap. */
#include <sys/syscall.h>
/* A child that is a user. */
#include <sys/wait.h>
#include <unistd.h>

#define COUNT(a) (sizeof(a) / sizeof *(a))
#define LONG64 "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn"
#define LONG LONG64 LONG64 LONG64 LONG64
#define QUEUE "names-behind-queue"

static char closed[] = "/tmp/names-behind-XXXXXX";
static char source[64];
static char spare[64];
static int closed_fd;

/* The calls to `name` from `dir`, each in a statement of its own. */
static void ask(const char *label, int dir, const char *name) {
    static const int flags[] = {O_CREAT, O_CREAT | O_EXCL, 0};
    printf("%s:", label);
    printf(" mkdir=%d", mkdirat(dir, name, 0755) ? errno : 0);
    printf(" file=%d", mknodat(dir, name, S_IFREG | 0644, 0) ? errno : 0);
    printf(" fifo=%d", mknodat(dir, name, S_IFIFO | 0644, 0) ? errno : 0);
    printf(" symlink=%d", symlinkat("x", dir, name) ? errno : 0);
    printf(" link=%d", linkat(AT_FDCWD, source, dir, name, 0) ? errno : 0);
    for (unsigned i = 0; i < COUNT(flags); i++) {
        int fd = openat(dir, name, flags[i] | O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC, 0644);
        printf("%s%d", i ? "," : " open=", fd < 0 ? errno : 0);
        if (fd >= 0) close(fd);
    }
    printf("\n");
    /* The calls that remove the name or move it, and a socket bound to it
       (a name a socket's address holds, from the root only). */
    printf("%s, gone:", label);
    printf(" unlink=%d", unlinkat(dir, name, 0) ? errno : 0);
    printf(" rmdir=%d", unlinkat(dir, name, AT_REMOVEDIR) ? errno : 0);
    printf(" from=%d", renameat(dir, name, AT_FDCWD, spare) ? errno : 0);
    printf(" to=%d", renameat(AT_FDCWD, source, dir, name) ? errno : 0);
    printf(" swap=%d", syscall(SYS_renameat2, AT_FDCWD, source, dir, name, 2 /* RENAME_EXCHANGE */) ? errno : 0);
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (dir == AT_FDCWD && strlen(name) < sizeof address.sun_path) {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        strcpy(address.sun_path, name);
        printf(" bind=%d", bind(fd, (struct sockaddr *)&address, sizeof address) ? errno : 0);
        close(fd);
    }
    printf("\n");
}

/* From a working directory behind the closed directory: an old name whose
   directory is not there, or is a file, answers before the new name's way,
   and a way that steps up into the closed directory is closed itself. */
static void here(void) {
    static const char *const olds[] = {"none/x", "file/x", "../dev/null/x"};
    char new[128];
    snprintf(new, sizeof new, "%s/dev/null", closed);
    for (unsigned i = 0; i < COUNT(olds); i++) {
        char old[128];
        snprintf(old, sizeof old, "/proc/self/cwd/%s", olds[i]);
        printf("moved from here %u: %d\n", i, rename(old, new) ? errno : 0);
    }
}

/* A name of the kernel's that is reached, moved to or from a plain name
   behind the closed directory, and an old name whose directory is not
   there. */
static void mixed(void) {
    static const char *const olds[] = {"/dev/null", "/proc/version", NULL,          NULL,       "/proc/none/x",
                                       "/dev/null/x", "/proc/version/", "/dev/null/", "/tmp/",   "/proc/none/"};
    static const char *const news[] = {NULL,       NULL,       "/proc/new", "/dev/new", "dev/null",
                                       "dev/null", "dev/null", "dev/null",  "dev/null", "dev/null"};
    for (unsigned i = 0; i < COUNT(olds); i++) {
        char old[128], new[128];
        snprintf(old, sizeof old, "%s", olds[i] ? olds[i] : "");
        if (!olds[i]) snprintf(old, sizeof old, "%s/plain/d", closed);
        if (news[i] && news[i][0] == '/') snprintf(new, sizeof new, "%s", news[i]);
        else snprintf(new, sizeof new, "%s/%s", closed, news[i] ? news[i] : "plain/new");
        printf("moved %u: %d\n", i, rename(old, new) ? errno : 0);
    }
}

/* A link's old name that is not there comes before the new name's way,
   and a link that is there is the name, with a slash after it too, though
   it leads behind the closed directory. */
static void others(void) {
    static const char *const olds[] = {"-missing", "-file/x", NULL};
    static const char *const news[] = {"x", "plain/x", "dev/x"};
    for (unsigned o = 0; o < COUNT(olds); o++)
        for (unsigned n = 0; n < COUNT(news); n++) {
            char old[128], new[128];
            snprintf(old, sizeof old, "%s%s", closed, olds[o] ? olds[o] : "");
            snprintf(new, sizeof new, "%s/%s", closed, news[n]);
            printf("old %u to %s: %d\n", o, news[n], link(olds[o] ? old : "/proc/missing", new) ? errno : 0);
        }
    static const char *const ends[] = {"", "/"};
    for (unsigned e = 0; e < COUNT(ends); e++) {
        char name[128];
        snprintf(name, sizeof name, "%s-link%s", closed, ends[e]);
        printf("a link%s: link=%d", ends[e], link(source, name) ? errno : 0);
        printf(" mkdir=%d", mkdir(name, 0755) ? errno : 0);
        printf(" rmdir=%d", rmdir(name) ? errno : 0);
        printf(" from=%d", rename(name, spare) ? errno : 0);
        printf(" to=%d\n", rename(source, name) ? errno : 0);
    }
    /* A queue's descriptor given a name behind the closed directory. */
    char name[128];
    snprintf(name, sizeof name, "%s/x", closed);
    mqd_t queue = mq_open("/" QUEUE "-own", O_CREAT | O_RDONLY, 0600, NULL);
    printf("a queue's descriptor: %d", queue < 0 ? errno : 0);
    printf(" link=%d\n", linkat(queue, "", AT_FDCWD, name, AT_EMPTY_PATH) ? errno : 0);
    if (queue >= 0) mq_close(queue);
    mq_unlink("/" QUEUE "-own");
    /* The same link through the working directory's own link. */
    snprintf(name, sizeof name, "/proc/self/cwd/%s-link/", closed + sizeof "/tmp/" - 1);
    printf("from here: %d", chdir("/tmp") ? errno : 0);
    printf(" link=%d", link(source, name) ? errno : 0);
    printf(" mkdir=%d", mkdir(name, 0755) ? errno : 0);
    printf(" unlink=%d", unlink(name) ? errno : 0);
    printf(" from=%d", rename(name, spare) ? errno : 0);
    printf(" to=%d\n", rename(source, name) ? errno : 0);
    /* And a new name so written, behind the closed directory. */
    snprintf(name, sizeof name, "/proc/self/cwd/%s/dev/new/", closed + sizeof "/tmp/" - 1);
    printf("from here, behind: mkdir=%d", mkdir(name, 0755) ? errno : 0);
    printf(" file=%d", mknod(name, S_IFREG | 0644, 0) ? errno : 0);
    printf(" fifo=%d", mknod(name, S_IFIFO | 0644, 0) ? errno : 0);
    printf(" symlink=%d", symlink("x", name) ? errno : 0);
    printf(" unlink=%d", unlink(name) ? errno : 0);
    printf(" rmdir=%d\n", rmdir(name) ? errno : 0);
}

static void all(void) {
    static const char *const links[] = {"dev", "queues", "proc", "plain"};
    static const char *const names[] = {"null", QUEUE, "self", "d", "new", "new/", ".", "..", LONG};
    static const char *const shown[] = {"null", "queue", "self", "d", "new", "new/", ".", "..", "LONG"};
    for (unsigned l = 0; l < COUNT(links); l++)
        for (unsigned n = 0; n < COUNT(names); n++) {
            char path[512], label[64];
            snprintf(path, sizeof path, "%s/%s/%s", closed, links[l], names[n]);
            snprintf(label, sizeof label, "%s/%s", links[l], shown[n]);
            ask(label, AT_FDCWD, path);
            snprintf(path, sizeof path, "%s/%s", links[l], names[n]);
            snprintf(label, sizeof label, "from it, %s/%s", links[l], shown[n]);
            ask(label, closed_fd, path);
        }
}

int main(void) {
    char name[128];
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!mkdtemp(closed)) return 1;
    snprintf(source, sizeof source, "%s-file", closed);
    snprintf(spare, sizeof spare, "%s-spare", closed);
    int fd = open(source, O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) return 1;
    close(fd);
    mqd_t queue = mq_open("/" QUEUE, O_CREAT | O_RDONLY, 0644, NULL);
    printf("queue %d\n", queue == (mqd_t)-1 ? errno : 0);
    snprintf(name, sizeof name, "%s/dev", closed);
    if (symlink("/dev", name)) return 1;
    snprintf(name, sizeof name, "%s/queues", closed);
    if (symlink("/dev/mqueue", name)) return 1;
    snprintf(name, sizeof name, "%s/proc", closed);
    if (symlink("/proc", name)) return 1;
    snprintf(name, sizeof name, "%s/plain", closed);
    if (mkdir(name, 0777) || chmod(name, 0777)) return 1;
    char behind[128];
    snprintf(behind, sizeof behind, "%s/x", closed);
    snprintf(name, sizeof name, "%s-link", closed);
    if (symlink(behind, name)) return 1;
    snprintf(name, sizeof name, "%s/plain/d", closed);
    if (mkdir(name, 0777)) return 1;
    snprintf(name, sizeof name, "%s/plain/file", closed);
    if (mknod(name, S_IFREG | 0644, 0)) return 1;
    closed_fd = open(closed, O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (closed_fd < 0) return 1;
    fflush(stdout);
    pid_t child = fork();
    if (!child) {
        snprintf(name, sizeof name, "%s/plain", closed);
        if (chdir(name) || setegid(65534) || seteuid(65534)) _exit(1);
        here();
        all();
        others();
        mixed();
        fflush(stdout);
        _exit(0);
    }
    int status = -1;
    waitpid(child, &status, 0);
    printf("child %d\n", status);
    /* Nothing was made. */
    static const char *const made[] = {"/dev/new", "/dev/mqueue/new", "/proc/new"};
    for (unsigned i = 0; i < COUNT(made); i++)
        printf("made %u: %d\n", i, access(made[i], F_OK) ? errno : 0);
    /* Nothing was removed or moved. */
    int queue_there = access("/dev/mqueue/" QUEUE, F_OK) ? errno : 0;
    int file_there = access(source, F_OK) ? errno : 0;
    int spare_there = access(spare, F_OK) ? errno : 0;
    snprintf(name, sizeof name, "%s/plain/d", closed);
    int inner_there = access(name, F_OK) ? errno : 0;
    printf("queue still %d, file still %d, spare %d", queue_there, file_there, spare_there);
    printf(", directory %d\n", inner_there);
    snprintf(name, sizeof name, "%s/plain/file", closed);
    unlink(name);
    snprintf(name, sizeof name, "%s/plain/d", closed);
    mq_unlink("/" QUEUE);
    if (unlink(spare)) rmdir(spare);
    rmdir(name);
    /* A thing made by a call that went through is removed again. */
    snprintf(name, sizeof name, "%s/plain/new", closed);
    if (unlink(name)) rmdir(name);
    snprintf(name, sizeof name, "%s/plain", closed);
    rmdir(name);
    snprintf(name, sizeof name, "%s/dev", closed);
    unlink(name);
    snprintf(name, sizeof name, "%s/queues", closed);
    unlink(name);
    snprintf(name, sizeof name, "%s/proc", closed);
    unlink(name);
    rmdir(closed);
    snprintf(name, sizeof name, "%s-link", closed);
    unlink(name);
    unlink(source);
    printf("the end\n");
    return 0;
}
