/* Whether another user may watch (inotify) and mark (fanotify) the files of a
   process of root, as for reading them, compared with Linux: by their names, by
   a symbolic link to them, by the link of a descriptor root opened, and by that
   descriptor alone, with each hidepid= of /proc. It has a mount namespace and a
   /tmp of its own. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fanotify.h>
#include <sys/inotify.h>
#include <sys/mount.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *const names[] = {"", "task", "task/%d", "task/%d/comm", "task/%d/fdinfo", "comm", "stat", "environ", "fd", "fdinfo", "fdinfo/0", "ns", "net"};
enum { NAMES = sizeof names / sizeof *names };

static int answer(long r) { return r < 0 ? errno : 0; }
static int watched(const char *path) {
    int on = inotify_init1(IN_NONBLOCK), said = answer(inotify_add_watch(on, path, IN_ALL_EVENTS));
    close(on);
    return said;
}
static int marked(int at, const char *path) {
    int on = fanotify_init(FAN_CLASS_NOTIF | FAN_NONBLOCK | FAN_REPORT_FID, 0);
    if (on < 0) return -errno;
    int said = answer(fanotify_mark(on, FAN_MARK_ADD, FAN_OPEN, at, path));
    close(on);
    return said;
}
static void both(const char *how, const char *path) {
    int inotify = watched(path), fanotify = marked(AT_FDCWD, path);
    printf(" %s %d %d,", how, inotify, fanotify);
}
static void with(int hidden) {
    char path[96], link[64], options[16], b[1];
    int fds[NAMES], hold[2];
    printf("hidepid %d\n", hidden), fflush(stdout);
    pipe(hold);
    int no = answer(mount("none", "/proc", "proc", 0, NULL));
    int pid = fork();
    if (pid == 0) close(hold[1]), read(hold[0], b, 1), _exit(0);
    for (int i = 0; i < NAMES; i++) {
        int at = sprintf(path, "/proc/%d/", pid);
        sprintf(path + at, names[i], pid), fds[i] = open(path, O_RDONLY);
        sprintf(link, "/tmp/link%d", i), unlink(link), symlink(path, link);
    }
    sprintf(options, "hidepid=%d", hidden);
    int again = answer(mount("none", "/proc", NULL, MS_REMOUNT, options));
    printf("  mounted %d, again %d\n", no, again), fflush(stdout);
    int other = fork();
    if (other == 0) {
        /* hidepid= hides nothing from group 0, which sudo leaves among the groups. */
        no = setgroups(0, NULL) || setgid(65534) || setuid(65534), printf("  not root %d\n", !no);
        for (int i = 0; i < NAMES; i++) {
            int at = sprintf(path, "/proc/%d/", pid);
            sprintf(path + at, names[i], pid);
            printf("  %s:", *names[i] ? names[i] : "its directory"), both("name", path);
            sprintf(link, "/tmp/link%d", i), both("symbolic link", link);
            sprintf(link, "/proc/self/fd/%d", fds[i]), both("descriptor's link", link);
            printf(" descriptor %d\n", marked(fds[i], NULL));
        }
        fflush(stdout), _exit(0);
    }
    waitpid(other, NULL, 0), close(hold[1]), close(hold[0]), waitpid(pid, NULL, 0);
    for (int i = 0; i < NAMES; i++) close(fds[i]);
    printf("  unmounted %d\n", answer(umount("/proc"))), fflush(stdout);
}
int main(void) {
    int no = answer(unshare(CLONE_NEWNS));
    if (!no) no = answer(mount("none", "/", NULL, MS_REC | MS_PRIVATE, NULL));
    if (!no) no = answer(mount("none", "/tmp", "tmpfs", 0, "mode=1777"));
    printf("a mount namespace %d\n", no);
    for (int hidden = 0; hidden < 3; hidden++) with(hidden);
    puts("done");
    return 0;
}
