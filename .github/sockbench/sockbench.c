// sockbench <kind u|d|t|p> <size> <rounds>: sends and receives one message a
// round in one thread: u AF_UNIX stream, d AF_UNIX datagram, t TCP over
// loopback, p UDP, n netlink to another socket, k a netlink request with one
// answer, q a netlink dump of all links. Exits 0; the caller times it.
static long sys(long n, long a, long b, long c, long d, long e, long f) {
  long r; register long r10 __asm__("r10") = d; register long r8 __asm__("r8") = e; register long r9 __asm__("r9") = f;
  __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
  return r;
}
static char buf[65536] __attribute__((aligned(4096))); // whole pages, which are all written before a connection is made
static void die(long code) { for (;;) sys(231, code, 0, 0, 0, 0, 0); }
static long ok(long r, long code) { if (r < 0) die(code); return r; }
static long num(const char *s) { long n = 0; while (*s) n = n * 10 + (*s++ - '0'); return n; }
__attribute__((used)) void entry(long *sp) {
  char **argv = (char **)(sp + 1); if (sp[0] != 4 && !(sp[0] == 5 && (argv[1][0] == 'R' || argv[1][0] == 'F'))) die(2);
  char kind = argv[1][0]; int stamps = kind == 'S' || kind == 'T';
  if (stamps) kind = kind == 'S' ? 'p' : 't'; // with a transmit stamp each
  long size = num(argv[2]), rounds = num(argv[3]); int fds[2];
  if (kind == 'h') { // h <port> <bytes>: receives that many bytes from the host's server
    for (long i = 0; i < (long)sizeof buf; i += 4096) buf[i] = 1;
    unsigned char name[16] = {2, 0, size >> 8, size & 255, 127, 0, 0, 1};
    int s = ok(sys(41, 2, 1, 0, 0, 0, 0), 20); long all = 0, n;
    ok(sys(42, s, (long)name, 16, 0, 0, 0), 21);
    while ((n = ok(sys(0, s, (long)buf, sizeof buf, 0, 0, 0), 22))) all += n;
    die(all == rounds ? 0 : 23);
  }
  if (kind == 'w') { // w <port> <bytes>: sends that many bytes to the host's server, which ends after the last
    for (long i = 0; i < (long)sizeof buf; i += 4096) buf[i] = 1;
    unsigned char name[16] = {2, 0, size >> 8, size & 255, 127, 0, 0, 1};
    int s = ok(sys(41, 2, 1, 0, 0, 0, 0), 20); long all = 0;
    ok(sys(42, s, (long)name, 16, 0, 0, 0), 21);
    while (all < rounds) all += ok(sys(1, s, (long)buf, rounds - all < (long)sizeof buf ? rounds - all : (long)sizeof buf, 0, 0, 0), 22);
    ok(sys(48, s, 1, 0, 0, 0, 0), 23);
    die(sys(0, s, (long)buf, 1, 0, 0, 0) == 0 ? 0 : 24);
  }
  if (kind == 'F') { // F <port> <count> <MiB>: that many connections with data nobody reads, then one that receives that much
    unsigned char name[16] = {2, 0, size >> 8, size & 255, 127, 0, 0, 1}; long all = 0, n, t[4], s;
    for (long i = 0; i < rounds; i++) ok(sys(42, ok(sys(41, 2, 1, 0, 0, 0, 0), 24), (long)name, 16, 0, 0, 0), 25);
    long pause[2] = {1, 0}; sys(35, (long)pause, 0, 0, 0, 0, 0);
    ok(sys(42, s = ok(sys(41, 2, 1, 0, 0, 0, 0), 24), (long)name, 16, 0, 0, 0), 25); (void)t;
    while ((n = ok(sys(0, s, (long)buf, sizeof buf, 0, 0, 0), 26))) all += n;
    die(all == num(argv[4]) << 20 ? 0 : 27);
  }
  if (kind == 'R') { // R <port> <count> <KiB>: connects that often, has data waiting, writes that much new memory, then reads all to the end
    unsigned char name[16] = {2, 0, size >> 8, size & 255, 127, 0, 0, 1}; static int s[1024]; long all = 0, n;
    for (long i = 0; i < rounds; i++) ok(sys(42, s[i] = ok(sys(41, 2, 1, 0, 0, 0, 0), 24), (long)name, 16, 0, 0, 0), 25);
    long pause[2] = {1, 0}; sys(35, (long)pause, 0, 0, 0, 0, 0);
    volatile char *more = (volatile char *)sys(9, 0, num(argv[4]) * 1024 + 4096, 3, 0x22, -1, 0);
    for (long i = 0; i < num(argv[4]); i += 4) more[i * 1024] = 1;
    for (long i = 0; i < rounds; i++) while ((n = ok(sys(0, s[i], (long)buf, sizeof buf, 0, 0, 0), 26))) all += n;
    die(all && all % rounds == 0 ? 0 : 27);
  }
  if (kind == 'H' || kind == 'G') { // H <port> <count>: connects that often, reads nothing, says so and stays; G the same, not having read its last page before
    static const char said[] = "r"; if (kind == 'H') (void)*(const volatile char *)said;
    unsigned char name[16] = {2, 0, size >> 8, size & 255, 127, 0, 0, 1};
    for (long i = 0; i < rounds; i++) ok(sys(42, ok(sys(41, 2, 1, 0, 0, 0, 0), 24), (long)name, 16, 0, 0, 0), 25);
    sys(1, 1, (long)said, 1, 0, 0, 0);
    for (;;) sys(34, 0, 0, 0, 0, 0, 0);
  }
  if (kind == 'k' || kind == 'q') {
    unsigned char ask[32] = {32, 0, 0, 0, 18, 0, 1, kind == 'q' ? 3 : 0, 1};
    if (kind == 'k') ask[20] = 1; // the loopback device
    int s = ok(sys(41, 16, 3, 0, 0, 0, 0), 30);
    for (long i = 0; i < rounds; i++) {
      if (sys(1, s, (long)ask, 32, 0, 0, 0) != 32) die(31);
      for (int more = 1; more;) {
        long n = ok(sys(0, s, (long)buf, sizeof buf, 0, 0, 0), 32);
        if (kind == 'k') { if (*(unsigned short *)(buf + 4) != 16) die(33); more = 0; }
        for (long at = 0; kind == 'q' && at < n;) {
          int type = *(unsigned short *)(buf + at + 4);
          if (type == 3) more = 0; else if (type != 16) die(34);
          at += (*(unsigned *)(buf + at) + 3) & ~3u;
        }
      }
    }
    die(0);
  }
  if (kind == 'M' || kind == 'm' || kind == 'x') { // a group of 100 sockets, which read each (M) or are full (m), or 50 of each (x)
    static int to[100]; int one = 1, full = kind == 'M' ? 0 : kind == 'm' ? 100 : 50;
    unsigned char any[16] = {2}, name[16] = {2, 0, 0, 0, 239, 1, 1, 1}, joins[8] = {239, 1, 1, 1, 127, 0, 0, 1};
    for (int i = 0; i < 100; i++) {
      int len = 16; to[i] = ok(sys(41, 2, 2, 0, 0, 0, 0), 40);
      ok(sys(54, to[i], 1, 2, (long)&one, 4, 0), 41); ok(sys(49, to[i], (long)any, 16, 0, 0, 0), 42);
      ok(sys(51, to[i], (long)any, (long)&len, 0, 0, 0), 43); ok(sys(54, to[i], 0, 35, (long)joins, 8, 0), 44);
      if (i % 2 ? i / 2 + 50 < full : i / 2 < full) ok(sys(54, to[i], 1, 8, (long)&one, 4, 0), 45);
    }
    name[2] = any[2]; name[3] = any[3];
    int s = ok(sys(41, 2, 2, 0, 0, 0, 0), 46);
    ok(sys(54, s, 0, 32, (long)(joins + 4), 4, 0), 47); ok(sys(42, s, (long)name, 16, 0, 0, 0), 48);
    for (long i = 0; i < rounds; i++) {
      if (sys(1, s, (long)buf, size, 0, 0, 0) != size) die(49);
      for (int j = 0; j < 100; j++) if (j % 2 ? j / 2 + 50 >= full : j / 2 >= full) if (sys(0, to[j], (long)buf, sizeof buf, 0, 0, 0) != size) die(50);
    }
    for (int j = 0; j < 100; j++) if (j % 2 ? j / 2 + 50 < full : j / 2 < full) if (sys(45, to[j], (long)buf, sizeof buf, 0x40, 0, 0) != size) die(51);
    die(0);
  }
  if (kind == 'c' || kind == 'e') { // connects to a TCP (c) or AF_UNIX (e) listener, accepts and closes both, each round
    unsigned char name[16] = {2, 0, 0, 0, 127, 0, 0, 1}, own[5] = {1, 0, 0, 's', 'b'}; int len = 16, linger[2] = {1, 0};
    int tcp = kind == 'c', family = tcp ? 2 : 1, size_of = tcp ? 16 : 5; long at = (long)(tcp ? name : own);
    int l = ok(sys(41, family, 1, 0, 0, 0, 0), 60);
    ok(sys(49, l, at, size_of, 0, 0, 0), 61); ok(sys(50, l, 1, 0, 0, 0, 0), 62);
    if (tcp) ok(sys(51, l, at, (long)&len, 0, 0, 0), 63);
    for (long i = 0; i < rounds; i++) {
      int s = ok(sys(41, family, 1, 0, 0, 0, 0), 64);
      if (tcp) ok(sys(54, s, 1, 13, (long)linger, 8, 0), 65); // a reset, so that no port waits
      ok(sys(42, s, at, size_of, 0, 0, 0), 66); int a = ok(sys(43, l, 0, 0, 0, 0, 0), 67);
      ok(sys(3, s, 0, 0, 0, 0, 0), 68); ok(sys(3, a, 0, 0, 0, 0, 0), 69);
    }
    die(0);
  }
  if (kind == 'n') {
    unsigned name[3] = {16, 77, 0};
    fds[0] = ok(sys(41, 16, 3, 0, 0, 0, 0), 24); fds[1] = ok(sys(41, 16, 3, 0, 0, 0, 0), 25);
    ok(sys(49, fds[1], (long)name, 12, 0, 0, 0), 26); ok(sys(42, fds[0], (long)name, 12, 0, 0, 0), 27);
  }
  else if (kind == 'u' || kind == 'd') ok(sys(53, 1, kind == 'u' ? 1 : 2, 0, (long)fds, 0, 0), 3);
  else {
    unsigned char name[16] = {2, 0, 0, 0, 127, 0, 0, 1}; int len = 16; int type = kind == 't' ? 1 : 2;
    int l = ok(sys(41, 2, type, 0, 0, 0, 0), 4);
    ok(sys(49, l, (long)name, 16, 0, 0, 0), 5);
    if (type == 1) ok(sys(50, l, 1, 0, 0, 0, 0), 6);
    ok(sys(51, l, (long)name, (long)&len, 0, 0, 0), 7);
    fds[0] = ok(sys(41, 2, type, 0, 0, 0, 0), 8);
    ok(sys(42, fds[0], (long)name, 16, 0, 0, 0), 9);
    fds[1] = type == 1 ? ok(sys(43, l, 0, 0, 0, 0, 0), 10) : l;
  }
  int flags = 0x12; // sent, reported
  if (stamps) ok(sys(54, fds[0], 1, 37, (long)&flags, 4, 0), 13);
  for (long i = 0; i < rounds; i++) {
    if (sys(1, fds[0], (long)buf, size, 0, 0, 0) != size) die(11);
    for (long got = 0; got < size;) got += ok(sys(0, fds[1], (long)buf, sizeof buf, 0, 0, 0), 12);
    if (stamps && sys(45, fds[0], (long)buf, sizeof buf, 0x2040, 0, 0) <= size) die(14);
  }
  die(0);
}
__asm__(".globl _start\n_start: mov %rsp,%rdi\n and $-16,%rsp\n call entry\n");
