/** @file Test immutable views of linked pages at guest addresses. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "runner.h"

#if defined(__linux__) && defined(__x86_64__) && !defined(__ILP32__)
#include <relift/x64/native.h>
#include <assert.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

extern const uint8_t image[], helper[];
__asm__(".pushsection .rodata\n"
        ".balign 4096\n"
        "image: leaq -7(%rip), %rax; ret; .fill 4088,1,0xcc\n"
        "helper: mov $18,%eax; ret; .fill 4090,1,0xcc\n"
        ".popsection");

TEST(x64_native_view)
{
    uintptr_t addr = 0x100000000ull;
    uint8_t *p = (uint8_t *)addr;
    uintptr_t (*entry)(void) = (uintptr_t (*)(void))addr;
    assert(rl_x64_native_view(addr, image, 4096) == 0);
    assert(entry() == addr);
    assert(rl_x64_native_view(addr, helper, 4096) != 0);
    assert(entry() == addr);
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        struct rlimit limit = {0, 0};
        assert(!setrlimit(RLIMIT_CORE, &limit));
        *(volatile uint8_t *)p = 0;
        _exit(5);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    assert(entry() == addr && !munmap(p, 4096));
    assert(rl_x64_native_view(addr, image + 1, 4096) != 0);
    assert(rl_x64_native_view(addr + 1, image, 4096) != 0);
    assert(rl_x64_native_view(addr, image, 4095) != 0);
    assert(rl_x64_native_view(addr, helper, 4096) == 0);
    assert(entry() == 18 && !munmap(p, 4096));
    puts("native x64: RX placement, collision, protection and alternate page passed");
}
#else
TEST(x64_native_view)
{
    t_skip("Linux x86-64 host required");
}
#endif
