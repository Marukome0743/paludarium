// guest <base> <call> <mounts> <rounds>: prints the nanoseconds the rounds took.
// base/m holds that many mounts of tmpfs. stat and open (with its close) are of a
// file beside them, deep a stat eight directories down elsewhere, chdir of the directory
// it is in, info reads
// /proc/self/mountinfo to its end. own stats the first mount by its name,
// other by that name in upper case, which only finds it on a host that
// ignores case.
// A call whose name ends in B has bind mounts of folders of their own, in G
// too, which are removed. F and H bind files, and in H each has lost the name
// it was bound by and keeps another. W names the file from the working directory, D from
// a descriptor of its folder. link gives a file a second name and takes it away,
// rename moves one to another name and back. mkdir makes a folder and removes it, hmod
// changes a file's mode, times its times, and Trunc opens it to empty it.
// U unmounts the mounts before the rounds.
static long sys(long n, long a, long b, long c, long d, long e) {
  long r; register long r10 __asm__("r10") = d; register long r8 __asm__("r8") = e;
  __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
  return r;
}
static void die(long code) { for (;;) sys(231, code, 0, 0, 0, 0); }
static long ok(long r, long code) { if (r < 0) die(code); return r; }
static long num(const char *s) { long n = 0; while (*s) n = n * 10 + (*s++ - '0'); return n; }
static char path[4][256], buffer[1 << 16], text[32];
static long st[32];
static char *at(int i, const char *base, const char *rest) {
  char *p = path[i];
  while (*base) *p++ = *base++;
  while (*rest) *p++ = *rest++;
  *p = 0;
  return p;
}
static long now(void) { long t[2]; sys(228, 1, (long)t, 0, 0, 0); return t[0] * 1000000000 + t[1]; }
static void make(const char *name) { ok(sys(3, ok(sys(2, (long)name, 0102, 0644, 0, 0), 34), 0, 0, 0, 0), 35); }
static char *put(char *end, long n) { *--end = 0; do { *--end = '0' + n % 10; n /= 10; } while (n); return end; }
static void again(char **argv, char *how, long left, long began) {
  static char a[32], b[32];
  if (!left) {
    char *t = put(a + sizeof a, now() - began); long n = a + sizeof a - 1 - t;
    sys(1, 1, (long)t, n, 0, 0); die(0);
  }
  char *next[] = {argv[0], argv[1], how, put(a + sizeof a, left - 1), put(b + sizeof b, began), 0};
  char *env[] = {0};
  // The program is not at its host path here: its link tells where it is.
  static char name[4096]; if (how[0] == '-') ok(sys(89, (long)"/proc/self/exe", (long)name, sizeof name - 1, 0, 0), 18);
  sys(59, (long)(how[0] == '+' ? "/proc/self/exe" : name), (long)next, (long)env, 0, 0); die(14);
}
__attribute__((used)) void entry(long *sp) {
  char **argv = (char **)(sp + 1); if (sp[0] != 5) die(2);
  // Runs itself again as often as is left, then prints since when.
  if (argv[2][0] == '+' || argv[2][0] == '-') again(argv, argv[2], num(argv[3]), num(argv[4]));
  const char *base = argv[1]; char call = argv[2][0], second = argv[2][1], last = 0;
  for (char *c = argv[2]; *c; c++) last = *c;
  int files = last == 'F' || last == 'H', binds = files || last == 'B' || last == 'G';
  long mounts = num(argv[3]), rounds = num(argv[4]);
  sys(83, (long)base, 0755, 0, 0, 0);
  at(0, base, "/m"); ok(sys(83, (long)path[0], 0755, 0, 0, 0), 3);
  if (binds) { at(3, base, "/s"); ok(sys(83, (long)path[3], 0755, 0, 0, 0), 24); }
  for (long i = 0; i < mounts; i++) {
    char *p = at(0, base, "/m/k");
    p[0] = '0' + i / 100; p[1] = '0' + i / 10 % 10; p[2] = '0' + i % 10; p[3] = 0;
    if (files) make(path[0]); else ok(sys(83, (long)path[0], 0755, 0, 0, 0), 4);
    if (binds) {
      p = at(3, base, "/s/k"); p[0] = '0' + i / 100; p[1] = '0' + i / 10 % 10; p[2] = '0' + i % 10; p[3] = 0;
      if (files) make(path[3]); else ok(sys(83, (long)path[3], 0755, 0, 0, 0), 25);
      ok(sys(165, (long)path[3], (long)path[0], 0, 4096, 0), 26);
      if (last == 'G') ok(sys(84, (long)path[3], 0, 0, 0, 0), 27);
      if (last == 'H') { at(1, base, "/s/z"); char *q = path[1]; while (*q) q++; for (int k = -3; k < 1; k++) *q++ = p[k + 3];
        ok(sys(86, (long)path[3], (long)path[1], 0, 0, 0), 32); ok(sys(87, (long)path[3], 0, 0, 0, 0), 33); }
    } else if (call == 'u' || call == 'b') ok(sys(165, (long)path[0], (long)path[0], 0, 4096, 0), 5);
    else ok(sys(165, (long)"tmpfs", (long)path[0], (long)"tmpfs", 0, 0), 5);
    if (last == 'U') ok(sys(166, (long)path[0], 0, 0, 0, 0), 47);
  }
  char *p = at(1, base, "");
  for (int i = 0; i < 8; i++) { p[0] = '/'; p[1] = 'd'; p[2] = 0; p += 2; ok(sys(83, (long)path[1], 0755, 0, 0, 0), 6); }
  p[0] = '/'; p[1] = 'f'; p[2] = 0;
  at(0, base, "/m/beside");
  for (int i = 0; i < 2; i++) ok(sys(3, ok(sys(2, (long)path[i], 0102, 0644, 0, 0), 7), 0, 0, 0, 0), 8);
  at(2, base, "/m/k000"); at(3, base, "/M/K000");
  if (call == 'u' || call == 'L' || call == 'R' || call == 'm') at(2, base, "/m/gone");
  if (call == 'c') at(3, base, "/d/d/d/d/d/d/d/d");
  const char *looked = call == 'd' ? path[1] : call == 's' ? path[0] : second == 'w' ? path[2] : path[3];
  long from = -100;
  if (last == 'W' || last == 'D') {
    const char *in = call == 's' || call == 'o' ? "/m" : call == 'c' ? "/d" : "";
    at(3, base, in);
    if (last == 'W') ok(sys(80, (long)path[3], 0, 0, 0, 0), 36); else from = ok(sys(2, (long)path[3], 0200000, 0, 0, 0), 37);
    looked = call == 'd' ? "d/d/d/d/d/d/d/d/f" : call == 'c' ? "." : "beside";
  }
  long began = now();
  if (call == 'E' || call == 'P') again(argv, call == 'E' ? "+" : "-", rounds, began);
  for (long i = 0; i < rounds; i++) {
    if (call == 'o' && (last == 'W' || last == 'D')) ok(sys(3, ok(sys(257, from, (long)looked, 0, 0, 0), 38), 0, 0, 0, 0), 39);
    else if (last == 'D') ok(sys(262, from, (long)looked, (long)st, 0, 0), 40);
    else if (call == 'o' && second == 'p') ok(sys(3, ok(sys(2, (long)path[0], 0, 0, 0, 0), 9), 0, 0, 0, 0), 10);
    else if (call == 'l') ok(sys(89, (long)"/proc/self/exe", (long)buffer, sizeof buffer, 0, 0), 15);
    else if (call == 'x') ok(sys(3, ok(sys(2, (long)"/proc/self/exe", 0, 0, 0, 0), 16), 0, 0, 0, 0), 17);
    else if (call == 'u') {
      ok(sys(3, ok(sys(2, (long)path[2], 0102, 0644, 0, 0), 21), 0, 0, 0, 0), 22); ok(sys(87, (long)path[2], 0, 0, 0, 0), 23);
    } else if (call == 'L') {
      ok(sys(86, (long)path[0], (long)path[2], 0, 0, 0), 28); ok(sys(87, (long)path[2], 0, 0, 0, 0), 29);
    } else if (call == 'R') {
      ok(sys(82, (long)path[0], (long)path[2], 0, 0, 0), 30); ok(sys(82, (long)path[2], (long)path[0], 0, 0, 0), 31);
    } else if (call == 'i' || call == 'b') {
      long fd = ok(sys(2, (long)"/proc/self/mountinfo", 0, 0, 0, 0), 11);
      while (ok(sys(0, fd, (long)buffer, sizeof buffer, 0, 0), 12)) ;
      sys(3, fd, 0, 0, 0, 0);
    } else if (call == 'f') {
      long pid = ok(sys(57, 0, 0, 0, 0, 0), 19); if (!pid) die(0);
      ok(sys(61, pid, 0, 0, 0, 0), 20);
    } else if (call == 'm') {
      ok(sys(83, (long)path[2], 0755, 0, 0, 0), 41); ok(sys(84, (long)path[2], 0, 0, 0, 0), 42);
    } else if (call == 'h') ok(sys(90, (long)path[0], 0600 + (i & 1), 0, 0, 0), 43);
    else if (call == 't') ok(sys(280, -100, (long)path[0], 0, 0, 0), 44);
    else if (call == 'T') ok(sys(3, ok(sys(2, (long)path[0], 01001, 0, 0, 0), 45), 0, 0, 0, 0), 46);
    else ok(sys(call == 'c' ? 80 : 4, (long)looked, (long)st, 0, 0, 0), 13);
  }
  long took = now() - began, n = sizeof text;
  do { text[--n] = '0' + took % 10; took /= 10; } while (took);
  sys(1, 1, (long)(text + n), sizeof text - n, 0, 0);
  die(0);
}
__asm__(".globl _start\n_start: mov %rsp,%rdi\n and $-16,%rsp\n call entry\n");
