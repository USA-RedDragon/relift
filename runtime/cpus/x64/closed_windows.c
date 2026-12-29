#include <relift/x64/closed.h>
#if defined(_WIN32) && defined(__x86_64__) && defined(RL_X64_CLOSED_DEV) && !defined(RL_NO_NATIVE_EXEC)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

extern uint32_t rl_x64_closed_enter(uint64_t entry);
extern void rl_x64_closed_exit(void);
__asm__(".text\n"
        ".globl rl_x64_closed_enter\n"
        "rl_x64_closed_enter:\n"
        "push %rbx\n push %rbp\n push %rdi\n push %rsi\n"
        "push %r12\n push %r13\n push %r14\n push %r15\n"
        "sub $8,%rsp\n mov %rsp,%r15\n call *%rcx\n ud2\n"
        ".globl rl_x64_closed_exit\n"
        "rl_x64_closed_exit:\n"
        "mov %edi,%eax\n mov %r15,%rsp\n add $8,%rsp\n"
        "pop %r15\n pop %r14\n pop %r13\n pop %r12\n"
        "pop %rsi\n pop %rdi\n pop %rbp\n pop %rbx\n ret\n");

static const char *run_image(uint64_t entry, uint32_t *status)
{
    ULONG_PTR low, high;
    GetCurrentThreadStackLimits(&low, &high);
    if ((uintptr_t)&low < low + 65536 || (uintptr_t)&low >= high)
        return "native-x64-stack";
    *status = rl_x64_closed_enter(entry);
    const char *trace = getenv("RELIFT_X64_NATIVE_TRACE");
    if (trace && !strcmp(trace, "1"))
        fputs("native-x64: direct import\n", stderr);
    return NULL;
}

const char *rl_x64_closed_run(const unsigned char *image, uint64_t base, size_t size, uint64_t entry,
                              uint64_t slot, const rl_x64_span *spans, size_t count, uint32_t *status)
{
    SYSTEM_INFO host;
    GetNativeSystemInfo(&host);
    if (host.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64 || !IsProcessorFeaturePresent(PF_COMPARE_EXCHANGE128))
        return "native-x64-windows-cpu";
    uintptr_t shadow = 0;
    __asm__ volatile("rdsspq %0" : "+r"(shadow));
    if (shadow)
        return "native-x64-windows-shadow-stack";
    if (!base || base % host.dwAllocationGranularity || size < 8 || size > UINT64_MAX - base || entry - base >= size ||
        slot - base > size - 8 || !count)
        return "native-x64-address";
    void *start = (void *)(uintptr_t)base;
    void *p = VirtualAlloc(start, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p)
        return "native-x64-address";
    const char *reason = "native-x64-protection";
    DWORD old;
    uintptr_t target = (uintptr_t)rl_x64_closed_exit;
    memcpy(p, image, size);
    memcpy((uint8_t *)p + (slot - base), &target, sizeof target);
    if (!VirtualProtect(p, size, PAGE_READONLY, &old))
        goto out;
    for (size_t i = 0; i < count; ++i) {
        uint64_t off = spans[i].address - base;
        if (off >= size || spans[i].length > size - off ||
            !VirtualProtect((uint8_t *)p + off, spans[i].length, PAGE_EXECUTE_READ, &old))
            goto out;
    }
    if (!FlushInstructionCache(GetCurrentProcess(), p, size))
        goto out;
    reason = run_image(entry, status);
out:
    if (!VirtualFree(p, 0, MEM_RELEASE))
        return "native-x64-release";
    return reason;
}
#endif
