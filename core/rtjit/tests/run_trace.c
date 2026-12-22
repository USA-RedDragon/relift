/* Execute compiler output with W^X and report the fault offset and visible state. */
#define _GNU_SOURCE
#include <inttypes.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

struct env {
    __uint128_t *regs;
    uintptr_t mem;
    uint64_t *epoch;
    uint64_t expected_epoch;
    uint64_t next;
    uint32_t code;
    uint32_t pad;
    void *call;
    void *data;
};

static sigjmp_buf done;
static volatile uintptr_t fault_ip;
static __uint128_t regs[3] = { 11, 0, 0 };

static void fault(int sig, siginfo_t *info, void *context)
{
    (void)sig;
    (void)info;
    const ucontext_t *c = context;
    fault_ip = (uintptr_t)c->uc_mcontext.gregs[REG_RIP];
    siglongjmp(done, 1);
}

int main(void)
{
    const long page = sysconf(_SC_PAGESIZE);
    if (page != 4096)
        return 1;
    void *code = mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint64_t *data = mmap(NULL, (size_t)page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED || data == MAP_FAILED)
        return 2;
    const size_t len = fread(code, 1, (size_t)page, stdin);
    if (!len || len == (size_t)page || ferror(stdin) || mprotect(code, (size_t)page, PROT_READ | PROT_EXEC) ||
        mprotect((char *)data + page, (size_t)page, PROT_NONE))
        return 3;
    const struct sigaction sa = { .sa_sigaction = fault, .sa_flags = SA_SIGINFO };
    if (sigaction(SIGSEGV, &sa, NULL))
        return 4;
    uint64_t epoch = 1;
    struct env e = { .regs = regs, .mem = (uintptr_t)data, .epoch = &epoch, .expected_epoch = epoch };
    if (sigsetjmp(done, 1) == 0) {
        uint64_t (*run)(struct env *) = code;
        run(&e);
        return 5; /* The designated second load must fault. */
    }
    if (fault_ip < (uintptr_t)code || fault_ip >= (uintptr_t)code + len)
        return 6;
    printf("%" PRIuPTR " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n", fault_ip - (uintptr_t)code,
           (uint64_t)regs[0], (uint64_t)regs[1], (uint64_t)regs[2], data[0]);
    return munmap(code, (size_t)page) || munmap(data, (size_t)page * 2);
}
