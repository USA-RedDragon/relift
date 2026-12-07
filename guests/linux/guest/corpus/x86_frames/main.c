#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/*
 * Control flow that leaves a call by another way than its own return, on
 * x86: coroutines on stacks of their own (co_swap saves the callee-saved
 * registers on the running stack, stores the stack pointer in *save and
 * restores the ones saved on `to`; a new coroutine starts at co_boot, which
 * calls fn(arg) and never returns), a function that rewrites its return
 * address to an earlier return site (again), one that returns into another
 * function (hijack), and recursion deep enough to need more than a
 * megabyte of host stack.
 */
void co_swap(void **save, void *to);
void co_boot(void);
int redo_test(void);
void hijack(void (*fn)(void));
void nop_fn(void);

#if defined(__x86_64__)
__asm__(".text\n"
        ".globl co_swap\n"
        "co_swap:\n"
        "    push %rbp\n"
        "    push %rbx\n"
        "    push %r12\n"
        "    push %r13\n"
        "    push %r14\n"
        "    push %r15\n"
        "    mov %rsp, (%rdi)\n"
        "    mov %rsi, %rsp\n"
        "    pop %r15\n"
        "    pop %r14\n"
        "    pop %r13\n"
        "    pop %r12\n"
        "    pop %rbx\n"
        "    pop %rbp\n"
        "    ret\n"
        ".globl co_boot\n"
        "co_boot:\n"
        "    mov %r12, %rdi\n"
        "    call *%r13\n"
        "    ud2\n"
        ".globl nop_fn\n"
        "nop_fn:\n"
        "    ret\n"
        ".globl again\n"
        "again:\n"
        "    inc %eax\n"
        "    cmp $3, %eax\n"
        "    jae 1f\n"
        "    lea redo_site(%rip), %rcx\n"
        "    mov %rcx, (%rsp)\n"
        "1:  ret\n"
        ".globl redo_test\n"
        "redo_test:\n"
        "    xor %eax, %eax\n"
        "    call nop_fn\n"
        "redo_site:\n"
        "    call again\n"
        "    ret\n"
        ".globl hijack\n"
        "hijack:\n"
        "    pop %rax\n"
        "    push %rax\n"
        "    push %rdi\n"
        "    ret\n");
#elif defined(__i386__)
__asm__(".text\n"
        ".globl co_swap\n"
        "co_swap:\n"
        "    mov 4(%esp), %eax\n"
        "    mov 8(%esp), %edx\n"
        "    push %ebp\n"
        "    push %ebx\n"
        "    push %esi\n"
        "    push %edi\n"
        "    mov %esp, (%eax)\n"
        "    mov %edx, %esp\n"
        "    pop %edi\n"
        "    pop %esi\n"
        "    pop %ebx\n"
        "    pop %ebp\n"
        "    ret\n"
        ".globl co_boot\n"
        "co_boot:\n"
        "    sub $12, %esp\n"
        "    push %esi\n"
        "    call *%edi\n"
        "    ud2\n"
        ".globl nop_fn\n"
        "nop_fn:\n"
        "    ret\n"
        ".globl again\n"
        "again:\n"
        "    inc %eax\n"
        "    cmp $3, %eax\n"
        "    jae 1f\n"
        "    movl $redo_site, (%esp)\n"
        "1:  ret\n"
        ".globl redo_test\n"
        "redo_test:\n"
        "    xor %eax, %eax\n"
        "    call nop_fn\n"
        "redo_site:\n"
        "    call again\n"
        "    ret\n"
        ".globl hijack\n"
        "hijack:\n"
        "    pop %eax\n"
        "    pop %ecx\n"
        "    push %ecx\n"
        "    push %eax\n"
        "    push %ecx\n"
        "    ret\n");
#else
#error "x86 only"
#endif

#define WORKERS 3
#define STACK (256 * 1024)

struct worker {
    void *sp;
    int id;
    int done;
    long sum;
};

static void *main_sp;
static struct worker workers[WORKERS];
static struct worker *running;

static void yield(void) { co_swap(&running->sp, main_sp); }

/* Yields from a frame `n` calls deep, so the switch leaves several frames behind. */
__attribute__((noinline)) static long deep(int n, long k)
{
    if (n == 0) {
        yield();
        return k;
    }
    return deep(n - 1, k + n) + 1;
}

static void body(void *arg)
{
    struct worker *w = arg;
    for (int i = 0; i < 2000 + w->id * 500; i++) {
        w->sum += deep(i % 24, w->id) ^ i;
        yield();
    }
    w->done = 1;
    for (;;)
        yield();
}

static void start(struct worker *w, int id)
{
    char *stack = malloc(STACK);
    uintptr_t top = ((uintptr_t)(stack + STACK) & ~(uintptr_t)15) - 64;
    uintptr_t *s = (uintptr_t *)top;
#if defined(__x86_64__)
    *--s = 0;
    *--s = (uintptr_t)co_boot;
    *--s = 0;                   /* rbp */
    *--s = 0;                   /* rbx */
    *--s = (uintptr_t)w;        /* r12: arg */
    *--s = (uintptr_t)body;     /* r13: fn */
    *--s = 0;                   /* r14 */
    *--s = 0;                   /* r15 */
#else
    *--s = (uintptr_t)co_boot;
    *--s = 0;                   /* ebp */
    *--s = 0;                   /* ebx */
    *--s = (uintptr_t)w;        /* esi: arg */
    *--s = (uintptr_t)body;     /* edi: fn */
#endif
    w->sp = s;
    w->id = id;
}

static int hijacked;

static void landing(void) { hijacked++; }

/* Recursion past a megabyte of frames, returning through every one. */
__attribute__((noinline)) static long down(long n)
{
    volatile char pad[48];
    pad[0] = (char)n;
    return n == 0 ? 0 : 1 + down(n - 1) + (pad[0] & 0);
}

int main(void)
{
    for (int i = 0; i < WORKERS; i++)
        start(&workers[i], i);
    long rounds = 0;
    for (int live = WORKERS; live;) {
        live = 0;
        for (int i = 0; i < WORKERS; i++) {
            if (workers[i].done)
                continue;
            running = &workers[i];
            co_swap(&main_sp, workers[i].sp);
            rounds++;
            live += !workers[i].done;
        }
    }
    for (int i = 0; i < WORKERS; i++)
        printf("worker %d sum %ld\n", i, workers[i].sum);
    printf("rounds %ld\n", rounds);
    int redo = 0;
    for (int i = 0; i < 1000; i++)
        redo += redo_test();
    printf("redo %d\n", redo);
    for (int i = 0; i < 1000; i++)
        hijack(landing);
    printf("hijacked %d\n", hijacked);
    printf("down %ld\n", down(60000));
    return 0;
}
