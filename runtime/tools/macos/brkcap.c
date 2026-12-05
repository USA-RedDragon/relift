#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* How macOS ends a process at BRK #imm: the wait status for a few immediates inside and outside xnu's fatal ranges,
 * with and without a SIGTRAP handler installed. */
static void on_trap(int sig)
{
    (void)sig;
    _exit(42);
}

static void brk_b522(void) { __asm__ volatile("brk #0xb522"); }
static void brk_1(void) { __asm__ volatile("brk #0x1"); }
static void brk_afff(void) { __asm__ volatile("brk #0xafff"); }
static void brk_c000(void) { __asm__ volatile("brk #0xc000"); }
static void brk_c471(void) { __asm__ volatile("brk #0xc471"); }

static void run(const char *name, void (*f)(void), int handler)
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        if (handler)
            signal(SIGTRAP, on_trap);
        f();
        _exit(0);
    }
    int st = 0;
    waitpid(p, &st, 0);
    printf("%s handler=%d: status 0x%x", name, handler, st);
    if (WIFSIGNALED(st))
        printf(" signal %d core %d", WTERMSIG(st), WCOREDUMP(st) ? 1 : 0);
    if (WIFEXITED(st))
        printf(" exit %d", WEXITSTATUS(st));
    printf("\n");
}

int main(void)
{
    for (int h = 0; h < 2; h++) {
        run("brk #0xb522", brk_b522, h);
        run("brk #0x1", brk_1, h);
        run("brk #0xafff", brk_afff, h);
        run("brk #0xc000", brk_c000, h);
        run("brk #0xc471", brk_c471, h);
    }
    return 0;
}
