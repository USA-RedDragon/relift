#include <relift/x64/closed.h>
#if defined(_WIN32) && defined(__x86_64__) && defined(RL_X64_CLOSED_DEV) && defined(RL_X64_SCALAR_DEV) && !defined(RL_NO_NATIVE_EXEC)
#include <cpuid.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#ifndef RL_NATIVE_EXEC
#define RL_NATIVE_EXEC 1
#endif
#endif

#if defined(RL_NATIVE_EXEC) && defined(_WIN32) && defined(__x86_64__) && defined(RL_X64_CLOSED_DEV) && defined(RL_X64_SCALAR_DEV) && !defined(RL_NO_NATIVE_EXEC)

extern uint32_t rl_x64_closed_enter(uint64_t entry, rl_x64_scalar *scalar, void *host, void *guest);
extern void rl_x64_closed_scalar(void);
int rl_x64_closed_dispatch(rl_x64_scalar *scalar, const uint64_t *sp, uintptr_t frame, uint64_t *value);
int rl_x64_closed_dispatch(rl_x64_scalar *scalar, const uint64_t *sp, uintptr_t frame, uint64_t *value)
{
    scalar->sp = (uintptr_t)sp;
    if (scalar->sp < scalar->low || frame > scalar->high || frame - scalar->sp != scalar->depth + 8 || *sp != scalar->pc) {
        scalar->pending = -1;
        return 1;
    }
    scalar->pending = scalar->call(scalar->opaque, value);
    __asm__ volatile("cld" : : : "cc");
    if (!scalar->pending)
        scalar->resumed = 1;
    return scalar->pending;
}
extern void rl_x64_closed_exit(void);
__asm__(".text\n"
        ".globl rl_x64_closed_enter\n"
        "rl_x64_closed_enter:\n"
        "push %rbx\n push %rbp\n push %rdi\n push %rsi\n"
        "push %r12\n push %r13\n push %r14\n push %r15\n"
        "sub $40,%rsp\n mov %rsp,%r15\n mov %rdx,(%r15)\n mov %r8,8(%r15)\n mov %r9,16(%r15)\n"
        "mov %rcx,%r10\n xor %ecx,%ecx\n xgetbv\n mov %eax,24(%r15)\n mov %edx,28(%r15)\n xsave64 (%r8)\n"
        "xor %edx,%edx\n call *%r10\n ud2\n"
        ".globl rl_x64_closed_scalar\n"
        "rl_x64_closed_scalar:\n"
        "pushfq\n push %rcx\n push %rdx\n push %rsi\n push %rdi\n"
        "push %r8\n push %r9\n push %r10\n push %r11\n"
        "sub $48,%rsp\n mov 24(%r15),%eax\n mov 28(%r15),%edx\n"
        "mov 16(%r15),%r10\n xsave64 (%r10)\n mov 8(%r15),%r10\n xrstor64 (%r10)\n cld\n"
        "mov (%r15),%rcx\n lea 120(%rsp),%rdx\n mov %r15,%r8\n lea 32(%rsp),%r9\n"
        "call rl_x64_closed_dispatch\n test %eax,%eax\n jnz 1f\n"
        "mov 24(%r15),%eax\n mov 28(%r15),%edx\n mov 16(%r15),%r10\n xrstor64 (%r10)\n"
        "mov 32(%rsp),%rax\n add $48,%rsp\n"
        "pop %r11\n pop %r10\n pop %r9\n pop %r8\n"
        "pop %rdi\n pop %rsi\n pop %rdx\n pop %rcx\n popfq\n ret\n"
        "1: xor %edi,%edi\n"
        ".globl rl_x64_closed_exit\n"
        "rl_x64_closed_exit:\n"
        "mov %r15,%rsp\n cld\n mov 24(%r15),%eax\n mov 28(%r15),%edx\n"
        "mov 8(%r15),%r10\n xrstor64 (%r10)\n mov %edi,%eax\n add $40,%rsp\n"
        "pop %r15\n pop %r14\n pop %r13\n pop %r12\n"
        "pop %rsi\n pop %rdi\n pop %rbp\n pop %rbx\n ret\n");

enum { GUARANTEE_BYTES = 65536, PROBE_BYTES = 131072, WINDOW_BYTES = 8192 };

typedef struct {
    uint64_t entry;
    rl_x64_scalar *scalar;
    uint32_t status;
    volatile LONG finished;
    const char *reason;
} closed_job;

static const char *stack_check(uintptr_t low, uintptr_t high, uintptr_t sp, uint64_t limit, uint64_t depth)
{
    if (depth > 4096)
        return "native-x64-stack-depth";
    if (high > limit || sp >= high || low >= sp)
        return "native-x64-stack-bound";
    if (sp - low < PROBE_BYTES + GUARANTEE_BYTES + 4096)
        return "native-x64-stack-headroom";
    return NULL;
}

static DWORD run_guest(closed_job *job)
{
    rl_x64_scalar *scalar = job->scalar;
    ULONG guarantee = GUARANTEE_BYTES;
    if (!SetThreadStackGuarantee(&guarantee)) {
        job->reason = "native-x64-stack-guarantee";
        return 1;
    }
    ULONG_PTR low, high, sp;
    GetCurrentThreadStackLimits(&low, &high);
    __asm__ volatile("mov %%rsp,%0" : "=r"(sp));
    job->reason = stack_check(low, high, sp, scalar->limit, scalar->depth);
    if (job->reason)
        return 1;
    for (uintptr_t offset = 4096; offset <= PROBE_BYTES; offset += 4096)
        __asm__ volatile("testb $0,(%0)" : : "r"(sp - offset) : "cc", "memory");
    scalar->low = sp - WINDOW_BYTES;
    scalar->high = sp;
    unsigned a, b, c, d;
    job->reason = "native-x64-windows-xstate";
    __cpuid(1, a, b, c, d);
    if (!(c & bit_OSXSAVE) || __get_cpuid_max(0, NULL) < 13)
        return 1;
    __cpuid_count(13, 0, a, b, c, d);
    if (b < 576 || b > 65536)
        return 1;
    size_t stride = (b + 63u) & ~63u;
    unsigned char *state = VirtualAlloc(NULL, 2 * stride, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!state)
        return 1;
    job->reason = scalar->attach(scalar->opaque, scalar->low, scalar->high);
    if (!job->reason) {
        job->status = rl_x64_closed_enter(job->entry, scalar, state, state + stride);
        scalar->detach(scalar->opaque);
    }
    VirtualFree(state, 0, MEM_RELEASE);
    return job->reason != NULL;
}

static DWORD WINAPI run_thread(void *opaque)
{
    closed_job *job = opaque;
    DWORD code = run_guest(job);
    InterlockedExchange(&job->finished, 1);
    return code;
}

static const char *run_image(uint64_t entry, rl_x64_scalar *scalar, uint32_t *status)
{
    closed_job job = {.entry = entry, .scalar = scalar, .reason = "native-x64-stack-thread"};
    HANDLE thread = CreateThread(NULL, 2u << 20, run_thread, &job, 0, NULL);
    if (!thread)
        return job.reason;
    if (WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0) {
        while (!InterlockedCompareExchange(&job.finished, 0, 0))
            SwitchToThread();
        CloseHandle(thread);
        return "native-x64-stack-wait";
    }
    DWORD code;
    BOOL done = GetExitCodeThread(thread, &code);
    CloseHandle(thread);
    if (!done || code || job.reason)
        return job.reason ? job.reason : "native-x64-stack-thread";
    *status = job.status;
    if (scalar->pending < 0)
        return "native-x64-return-edge";
    const char *trace = getenv("RELIFT_X64_NATIVE_TRACE");
    if (trace && !strcmp(trace, "1")) {
        fputs("native-x64: registered stack\n", stderr);
        if (scalar->resumed)
            fputs("native-x64: resumed import\n", stderr);
        if (!scalar->pending)
            fputs("native-x64: direct import\n", stderr);
    }
    return NULL;
}

const char *rl_x64_closed_run(const unsigned char *image, uint64_t base, size_t size, uint64_t entry,
                              uint64_t slot, const rl_x64_span *spans, size_t count, rl_x64_scalar *scalar, uint32_t *status)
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
        slot - base > size - 8 || !count || !scalar || !scalar->attach || !scalar->detach ||
        (scalar->slot && (scalar->slot - base > size - 8 || !scalar->call)))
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
    if (scalar->slot) {
        target = (uintptr_t)rl_x64_closed_scalar;
        memcpy((uint8_t *)p + (scalar->slot - base), &target, sizeof target);
    }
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
    reason = run_image(entry, scalar, status);
out:
    if (!VirtualFree(p, 0, MEM_RELEASE))
        return "native-x64-release";
    return reason;
}
#endif
