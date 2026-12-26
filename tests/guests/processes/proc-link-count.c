/* The links of /proc that a walk follows, by /proc at two places, each counted
   as the walk comes to it (ELOOP after 40) and refused by the mount it is on
   (nosymfollow): where they lead, a `..` after them, and a second one. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef MS_NOSYMFOLLOW
#define MS_NOSYMFOLLOW 256
#endif
#define COUNT(a) (sizeof(a) / sizeof *(a))

static int error(long r) { return r < 0 ? errno : 0; }

/* On from where a link led to the directory of the links, T, whose parent has
   T/proc and T/other, /proc once more. `links` are those of /proc there. */
struct on {
    const char *rest;
    int links;
};
static const struct on root[] = {
    {"T/w", 0},
    {"/proc/self/cwd/..T/w", 2},
    {"T/proc/self/rootT/w", 2},
    {"T/other/self/root/..T/w", 2},
};
static const struct on into[] = {{"", 0}, {"/../w", 0}};
static const struct on beside[] = {{"/w", 0}, {"/other/self/rootT/w", 2}};
static const struct on other[] = {{"/self/rootT/w", 2}, {"/self/../../w", 1}};
static const struct on above[] = {{"/w", 0}};
static const char *const places[] = {"/proc", "T/proc", "T/proc/../other"};
static const char *const refused[] = {NULL, "/proc", "T/proc", "T/other"};

static const char *top;
static void spell(char *to, const char *way, int fd) {
    for (; *way; way++) {
        if (*way == 'T') to += sprintf(to, "%s", top);
        else if (*way == 'N') to += sprintf(to, "%d", fd);
        else *to++ = *way;
    }
    *to = 0;
}
static void nosymfollow(const char *place, int on) {
    char at[64];
    spell(at, place, 0);
    if (mount(NULL, at, NULL, MS_BIND | MS_REMOUNT | (on ? MS_NOSYMFOLLOW : 0), NULL)) printf(" remount %d", errno);
}
static int call(size_t which, const char *path) {
    struct stat st;
    int fd;
    switch (which) {
    case 0: fd = open(path, O_RDONLY); break;
    case 1: return error(stat(path, &st));
    case 2: return error(access(path, R_OK));
    case 3: return error(chdir(path));
    case 4: fd = open(path, O_WRONLY | O_CREAT, 0600); break;
    case 5: return error(unlink(path));
    default: return error(mkdir(path, 0755));
    }
    if (fd < 0) return errno;
    close(fd);
    return 0;
}
static void by(const char *way, int links, const char *cwd, int fd, const char *real) {
    static const char *const names[] = {"file", "file", "file", "", "new", "file", "made"};
    for (size_t r = 0; r < COUNT(refused); r++)
        for (int total = refused[r] ? 41 : 39; total <= 41; total++) {
            /* Refused by its mount, whatever the count. */
            int chain = (refused[r] ? 39 : total) - links;
            printf("%s from %s, %s refused, %d:", way, *cwd ? cwd : "/", refused[r] ? refused[r] : "none", chain + links);
            for (size_t which = 0; which < COUNT(names); which++) {
                char path[256], start[64], name[80];
                static const char *const made[] = {"new", "made", "file"};
                for (size_t i = 0; i < COUNT(made); i++) {
                    sprintf(name, "%s/%s", real, made[i]);
                    if (unlink(name)) rmdir(name);
                }
                close(open(name, O_WRONLY | O_CREAT, 0600));
                spell(start, *cwd ? cwd : "/", 0);
                if (chdir(start)) printf(" chdir %d", errno);
                spell(path, way, fd);
                sprintf(path + strlen(path), "/%d/%s", chain, names[which]);
                if (refused[r]) nosymfollow(refused[r], 1);
                int got = call(which, path);
                if (refused[r]) nosymfollow(refused[r], 0);
                printf(" %d", got);
            }
            printf("\n");
        }
}

int main(void) {
    static const struct {
        const char *to;
        const struct on *on, *up;
        size_t ons, ups;
    } ends[] = {
        {"", root, root, COUNT(root), COUNT(root)},
        {"T/w", into, beside, COUNT(into), COUNT(beside)},
        {"T/other", other, above, COUNT(other), COUNT(above)},
    };
    static const char *const links[] = {"cwd", "fd/N", "root"};
    char made[] = "/tmp/count-XXXXXX", real[64], name[96];
    umask(0);
    if (!mkdtemp(made) || chdir(made) || mkdir("w", 0755) || mkdir("w/real", 0755)) return 1;
    top = made;
    sprintf(real, "%s/w/real", made);
    for (int i = 1; i <= 41; i++) {
        char to[16];
        sprintf(to, "%d", i - 1);
        sprintf(name, "w/%d", i);
        if (symlink(i > 1 ? to : "real", name)) return 1;
    }
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) return 1;
    if (mkdir("proc", 0755) || mount("/proc", "proc", NULL, MS_BIND, NULL)) return 1;
    if (mkdir("other", 0755) || mount("/proc", "other", NULL, MS_BIND, NULL)) return 1;
    for (size_t p = 0; p < COUNT(places); p++)
        for (size_t e = 0; e < COUNT(ends); e++) {
            char at[64];
            spell(at, *ends[e].to ? ends[e].to : "/", 0);
            int fd = open(at, O_RDONLY | O_DIRECTORY);
            if (fd < 0) return 1;
            for (size_t l = 0; l < COUNT(links) - (e > 0); l++)
                for (int up = 0; up < 2; up++)
                    for (size_t i = 0; i < (up ? ends[e].ups : ends[e].ons); i++) {
                        const struct on *on = &(up ? ends[e].up : ends[e].on)[i];
                        char way[160];
                        sprintf(way, "%s/self/%s%s%s", places[p], links[l], up ? "/.." : "", on->rest);
                        by(way, 2 + on->links, ends[e].to, fd, real);
                    }
            close(fd);
        }
    /* What is no directory, before a dot. */
    static const char *const none[] = {"exe", "mounts", "ns/mnt", "comm", "fd/N", "fd/99", "fd/none"};
    static const char *const after[] = {"/..", "/../comm", "/."};
    sprintf(name, "%s/file", real);
    int fd = open(name, O_RDONLY | O_CREAT, 0600);
    for (size_t p = 0; p < 2; p++)
        for (size_t i = 0; i < COUNT(none); i++)
            for (size_t a = 0; a < COUNT(after); a++) {
                char way[96], path[128], at[96];
                sprintf(way, "%s/self/%s%s", places[p], none[i], after[a]);
                spell(path, way, fd);
                sprintf(at, "%s/by", made);
                unlink(at);
                if (symlink(path, at)) return 1;
                printf("%s:", way);
                for (size_t which = 0; which < 4; which++) printf(" %d", call(which, path));
                printf(", from a link");
                for (size_t which = 0; which < 4; which++) printf(" %d", call(which, at));
                printf("\n");
            }
    printf("the end\n");
    return 0;
}
