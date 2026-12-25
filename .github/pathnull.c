#define _GNU_SOURCE
#include <fcntl.h>
#include <unistd.h>
int main(int n, char **v) { int f = open("/dev/null", O_PATH); if (f < 0 || dup2(f, 0)) return 99; execv(v[1], v + 1); return 98; }
