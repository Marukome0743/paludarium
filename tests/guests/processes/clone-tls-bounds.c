/* Which addresses take as the new task's fs base, with CLONE_SETTLS, a
 * clone of a process, a clone3 of a process and a clone of a thread, and
 * whether the new task reads that base back. The new task runs no C: its fs base is not
 * one that C's own storage for a thread can use.
 *
 * Left out are the bases that arch_prctl takes with five levels of page
 * tables and refuses with four (from a page under bit 47 to two pages under
 * bit 56): what clone answers for those was measured with four levels
 * only. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define CLONE_SETTLS 0x80000
/* CLONE_VM, CLONE_FS, CLONE_FILES, CLONE_SIGHAND, CLONE_THREAD and
 * CLONE_SYSVSEM. */
#define THREAD (0x100 | 0x200 | 0x400 | 0x800 | 0x10000 | 0x40000)

/* The call, and in the new task: arch_prctl(ARCH_GET_FS), 1 for the base
 * asked for and 2 for another, which goes to `shared` before exit for a
 * thread and is the status of exit_group for a process. */
static long spawn(long number, long a, long b, long tls, uint64_t expect, volatile int *shared) {
    register long r10 __asm__("r10") = 0;
    register long r8 __asm__("r8") = tls;
    register uint64_t r12 __asm__("r12") = expect;
    register volatile int *r13 __asm__("r13") = shared;
    long result;
    __asm__ volatile(
        "syscall\n"
        "test %%rax, %%rax\n"
        "jnz 1f\n"
        "mov $158, %%eax\n"
        "mov $0x1003, %%edi\n"
        "lea -256(%%rsp), %%rsi\n"
        "syscall\n"
        "mov -256(%%rsp), %%rdi\n"
        "xor %%eax, %%eax\n"
        "cmp %%r12, %%rdi\n"
        "setne %%al\n"
        "add $1, %%eax\n"
        "test %%r13, %%r13\n"
        "jz 2f\n"
        "mov %%eax, (%%r13)\n"
        "mov $60, %%eax\n"
        "xor %%edi, %%edi\n"
        "syscall\n"
        "2: mov %%eax, %%edi\n"
        "mov $231, %%eax\n"
        "syscall\n"
        "1:\n"
        : "=a"(result)
        : "a"(number), "D"(a), "S"(b), "d"(0L), "r"(r10), "r"(r8), "r"(r12), "r"(r13)
        : "rcx", "r11", "memory");
    return result;
}

static void told(const char *what, const char *name, long result, int seen) {
    if (result < 0) {
        printf("%s %s: error %ld\n", what, name, -result);
    } else {
        printf("%s %s: made, %s\n", what, name,
               seen == 1 ? "the base read back" : seen == 2 ? "another base" : "nothing told");
    }
    fflush(stdout);
}

static int of_process(long result) {
    int status = 0;
    if (result <= 0 || waitpid((pid_t)result, &status, 0) < 0 || !WIFEXITED(status)) {
        return 0;
    }
    return WEXITSTATUS(status);
}

int main(void) {
    static const struct { const char *name; uint64_t base; } bases[] = {
        {"0", 0},
        {"a page", 0x10000},
        {"two pages under bit 47", 0x7fffffffe000ull},
        {"a page and a byte under bit 47", 0x7fffffffefffull},
        {"a page under bit 56", 0xfffffffffff000ull},
        {"bit 56", 0x100000000000000ull},
        {"bit 60", 0x1000000000000000ull},
        {"bit 63", 0x8000000000000000ull},
        {"the first of the kernel's half", 0xffff800000000000ull},
        {"the last page", 0xfffffffffffff000ull},
        {"all ones", ~0ull},
    };
    for (unsigned i = 0; i < sizeof bases / sizeof *bases; i++) {
        uint64_t base = bases[i].base;
        long result = spawn(56, SIGCHLD | CLONE_SETTLS, 0, (long)base, base, 0);
        told("clone of a process", bases[i].name, result, of_process(result));

        /* clone3's arguments: flags, pidfd, child_tid, parent_tid,
         * exit_signal, stack, stack_size, tls. */
        uint64_t args[11];
        memset(args, 0, sizeof args);
        args[0] = CLONE_SETTLS;
        args[4] = SIGCHLD;
        args[7] = base;
        result = spawn(435, (long)args, sizeof args, 0, base, 0);
        told("clone3 of a process", bases[i].name, result, of_process(result));

        /* One for each base: a thread that is late tells its own. */
        static volatile int told_by[sizeof bases / sizeof *bases];
        volatile int *seen = &told_by[i];
        char *stack = mmap(0, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        result = spawn(56, THREAD | CLONE_SETTLS, (long)(stack + 0x10000), (long)base, base, seen);
        for (int tries = 0; result > 0 && !*seen && tries < 2000; tries++) {
            usleep(2000);
        }
        int thread = *seen;
        told("clone of a thread", bases[i].name, result, thread);
    }
    /* A base that is refused, with flags that are refused too: which error
     * comes first. CLONE_THREAD with no CLONE_SIGHAND, CLONE_SIGHAND with no
     * CLONE_VM, and CLONE_NEWNS with CLONE_FS. */
    static const struct { const char *name; long flags; } refused[] = {
        {"a thread that shares no handlers", 0x10000 | 0x100},
        {"handlers shared without the memory", 0x800},
        {"a mount namespace with a shared root", 0x20000 | 0x200},
    };
    for (unsigned i = 0; i < sizeof refused / sizeof *refused; i++) {
        char *stack = mmap(0, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        long result = spawn(56, refused[i].flags | SIGCHLD | CLONE_SETTLS, (long)(stack + 0x10000), -1, ~0ull, 0);
        told("clone of", refused[i].name, result, of_process(result));
    }
    puts("done");
    return 0;
}
