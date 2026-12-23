/* The seven findings of the review of the eighth commit. */
#define main all_rows
#include "handle-mounts.c"
#undef main
static int bad(int r) { return r < 0 ? r : 0; }
static int un(const char *at) { return umount2(at, 0) ? errno : 0; }
static void one(int root, int way, int removed) { /* a tmpfs detached from a folder that is on no tmpfs */
    (void)root;
    static const char *const on[] = {"/sys/kernel", "/proc/self", "/dev/shm", "in/d"};
    tmpfs(on[way]);
    int at = open(on[way], O_RDONLY | O_DIRECTORY);
    int fd = openat(at, "f", O_RDWR | O_CREAT | O_EXCL, 0644);
    if (write(fd, "secret", 6) != 6) printf("no write: %d\n", errno);
    struct handle h = handle_of(at, "f");
    if (removed) unlinkat(at, "f", 0);
    int visible = by(at, &h, O_RDONLY);
    if (umount2(on[way], MNT_DETACH)) printf("no detach: %d\n", errno);
    printf("1 detached from %s, removed %d: before %d, after %d", on[way], removed, bad(visible), bad(by(at, &h, O_RDONLY)));
    close(fd), close(visible);
    printf(", held by nothing %d\n", bad(by(at, &h, O_RDONLY)));
}
static void two(int root, int how, int again) { /* a covered FIFO's end behind O_PATH */
    (void)root;
    mkfifo("in/d/p", 0644);
    struct handle h = handle_of(AT_FDCWD, "in/d/p");
    int at = open("in/d", O_RDONLY | O_DIRECTORY), end = open("in/d/p", O_RDONLY | O_NONBLOCK);
    if (how == 1) tmpfs("in/d");
    if (how == 2) unlink("in/d/p");
    int path = by(at, &h, O_PATH);
    if (again) path = through(path, O_PATH);
    close(end);
    printf("2 way %d, again %d: path %d, a writer finds a reader: %d\n", how, again, bad(path), bad(by(at, &h, O_WRONLY | O_NONBLOCK)));
}
static void three(int root, int flags, int covered_mount) { /* a linked FIFO opened on another mount than its visible name's */
    (void)root;
    mkfifo("in/d/p", 0644);
    struct handle h = handle_of(AT_FDCWD, "in/d/p");
    bind_to("in/d", "other/b");
    int at = open("other/b", O_RDONLY | O_DIRECTORY);
    if (covered_mount) tmpfs("other/b");
    int fd = by(at, &h, flags);
    close(at);
    if (covered_mount) umount2("other/b", 0);
    int busy = un("other/b"), as = -1;
    struct stat s = {0}, t = {0};
    fstat(fd, &s), stat("in/d/p", &t);
    as = by(fd, &h, O_RDWR | O_NONBLOCK);
    close(as), close(fd);
    printf("3 flags %o, covered %d: %d, umount %d, same device %d, an anchor %d, closed %d\n", flags, covered_mount, bad(fd), busy, s.st_dev == t.st_dev, bad(as), un("other/b"));
}
static void four(int root, int kind, int flags) { /* the mount of the first open, once only the handle's is left */
    (void)root;
    if (kind) mkfifo("in/d/f", 0644); else close(make("in/d/f", "secret"));
    struct handle h = handle_of(AT_FDCWD, "in/d/f");
    bind_to("in/d", "other/b"), bind_to("in/d", "cover");
    int first = open("cover/f", O_RDWR), at = open("other/b", O_RDONLY | O_DIRECTORY);
    unlink("in/d/f");
    int fd = by(at, &h, flags);
    close(at);
    int before = un("cover");
    close(first);
    int after = un("cover"), its = un("other/b");
    close(fd);
    printf("4 fifo %d, flags %o: %d, first %d then %d, its own %d then %d\n", kind, flags, bad(fd), before, after, its, un("other/b"));
}
static void five(int root, int moved, int held) { /* from a chroot */
    (void)root;
    mkdir("in/m", 0755), mkdir("in/to", 0755);
    bind_to("in/d", "in/m");
    close(make("in/d/f", "secret"));
    struct handle h = handle_of(AT_FDCWD, "in/d/f"), d = handle_of(AT_FDCWD, "in/d");
    int at = open("in/m", O_RDONLY | O_DIRECTORY), kept = held ? open("in/d/f", O_RDONLY) : -1;
    if (moved && mount("in/m", "in/to", NULL, MS_MOVE, NULL)) printf("not moved: %d\n", errno);
    umount("in/m");
    char wrong[600], here[300];
    if (!getcwd(here, sizeof here)) printf("no cwd\n");
    snprintf(wrong, sizeof wrong, "in%s/in/to", here);
    for (char *p = wrong + 3; (p = strchr(p, '/')); p++) { *p = 0; mkdir(wrong, 0755); *p = '/'; }
    mkdir(wrong, 0755);
    snprintf(wrong + strlen(wrong), 8, "/f");
    close(make(wrong, "wrong"));
    if (chroot("in") || chdir("/")) printf("no chroot: %d\n", errno);
    printf("5 moved %d, held %d: temporary %d ", moved, held, bad(by(at, &d, O_TMPFILE | O_RDWR)));
    tell("file", by(at, &h, O_RDONLY));
    close(kept);
}
static void six(int root, int side, int when) { /* the old root, read-only */
    (void)root;
    const char *f = "/handle-seven-file";
    unlink(f);
    close(make(f, "secret"));
    struct handle h = handle_of(AT_FDCWD, f);
    int early = open("/", O_RDONLY | O_DIRECTORY);
    tmpfs("cover");
    mkdir("cover/old", 0755), mkdir("cover/w", 0755);
    bind_to("/", "cover/w");
    int held = open("cover/w/handle-seven-file", O_RDONLY);
    if (side == 0) unlink(f);
    if (syscall(SYS_pivot_root, "cover", "cover/old") || chdir("/")) printf("not pivoted: %d\n", errno);
    printf("6 removed %d, before %d: read-only %d", !side, !when, remount_read_only("/old"));
    int at = when ? open("/old", O_RDONLY | O_DIRECTORY) : early;
    int written = by(at, &h, O_RDWR), cut = by(at, &h, O_RDONLY | O_TRUNC);
    struct stat s;
    fstat(held, &s);
    printf(": %d, truncated %d, %d bytes left\n", bad(written), bad(cut), (int)s.st_size);
    unlink("/w/handle-seven-file");
}
static int closing;
static pthread_barrier_t both;
static void *closes(void *unused) { pthread_barrier_wait(&both); close(closing); return unused; }
static void seven(int root, int kind, int way) { /* the last close while the name goes */
    (void)root;
    int stuck = 0, found = 0;
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < 1500; i++) {
        tmpfs("in/d");
        if (kind) mkfifo("in/d/p", 0644); else close(make("in/d/p", "x"));
        struct handle h = handle_of(AT_FDCWD, "in/d/p");
        int at = open("in/d", O_RDONLY | O_DIRECTORY);
        closing = open("in/d/p", O_RDWR);
        if (way) close(open("in/d/q", O_CREAT | O_RDWR, 0600));
        pthread_t t;
        pthread_barrier_init(&both, NULL, 2);
        pthread_create(&t, NULL, closes, NULL);
        pthread_barrier_wait(&both);
        for (volatile int n = 0; n < i % 50 * 20; n++) ;
        if (way) rename("in/d/q", "in/d/p"); else unlink("in/d/p");
        pthread_join(t, NULL);
        int fd = by(at, &h, O_RDONLY | O_NONBLOCK);
        if (fd >= 0) found++, close(fd);
        close(at);
        if (umount2("in/d", 0)) { stuck++; umount2("in/d", MNT_DETACH); }
    }
    printf("7 fifo %d, rename %d: %d busy, %d found\n", kind, way, stuck, found);
}
static void all(int root) {
    for (int w = 0; w < 4; w++) for (int r = 0; r < 2; r++) apart(one, root, w, r);
    for (int w = 0; w < 3; w++) for (int r = 0; r < 2; r++) apart(two, root, w, r);
    static const int fl[] = {O_RDWR | O_NONBLOCK, O_PATH};
    for (int w = 0; w < 2; w++) for (int r = 0; r < 2; r++) apart(three, root, fl[w], r);
    for (int w = 0; w < 2; w++) for (int r = 0; r < 2; r++) apart(four, root, w, fl[r]);
    for (int w = 0; w < 2; w++) for (int r = 0; r < 2; r++) apart(five, root, w, r);
    for (int w = 0; w < 2; w++) for (int r = 0; r < 2; r++) apart(six, root, w, r);
    for (int w = 0; w < 2; w++) for (int r = 0; r < 2; r++) apart(seven, root, w, r);
}
int main(void) {
    char dir[] = "/tmp/handle-seven-XXXXXX";
    alarm(55);
    umask(0);
    if (unshare(CLONE_NEWNS) || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) || !mkdtemp(dir)) return 1;
    tmpfs(dir);
    if (chdir(dir)) return 1;
    int root = open(".", O_RDONLY | O_DIRECTORY);
    child(all, root);
    close(root);
    if (chdir("/") || umount2(dir, MNT_DETACH) || rmdir(dir)) printf("left something: %d\n", errno);
    return 0;
}
