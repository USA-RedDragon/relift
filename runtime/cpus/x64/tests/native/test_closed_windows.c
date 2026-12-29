#include "../../windows/closed_windows.c"
#include <cpuid.h>

static DWORD caller;
extern void stack_guest(void), stack_resume(void);
__asm__(".text\n.globl stack_guest\nstack_guest:\n"
        "push %rax\n cld\n"
        "movl $0x3f80,(%rsp)\n ldmxcsr (%rsp)\n movw $0x77f,(%rsp)\n fldcw (%rsp)\n"
        ".irp reg,6,7,8,9,10,11,12,13,14,15\n"
        "mov $\\reg,%eax\n vmovd %eax,%xmm0\n vpbroadcastd %xmm0,%ymm\\reg\n .endr\n"
        "call rl_x64_closed_scalar\n"
        ".globl stack_resume\nstack_resume:\n"
        "mov %eax,%edi\n pushfq\n pop %rax\n test $1024,%eax\n jnz 2f\n"
        "stmxcsr (%rsp)\n cmpl $0x3f80,(%rsp)\n jne 3f\n"
        "fnstcw (%rsp)\n cmpw $0x77f,(%rsp)\n jne 4f\n"
        ".irp reg,6,7,8,9,10,11,12,13,14,15\n"
        "mov $\\reg,%eax\n vmovd %eax,%xmm0\n vpbroadcastd %xmm0,%ymm0\n"
        "vpcmpeqd %ymm\\reg,%ymm0,%ymm0\n vpmovmskb %ymm0,%ecx\n cmp $-1,%ecx\n jne 5f\n .endr\n"
        "jmp rl_x64_closed_exit\n"
        "2: mov $92,%edi\n jmp rl_x64_closed_exit\n"
        "3: mov $93,%edi\n jmp rl_x64_closed_exit\n"
        "4: mov $94,%edi\n jmp rl_x64_closed_exit\n"
        "5: lea 100(%rax),%edi\n jmp rl_x64_closed_exit\n");

static unsigned registrations, releases;
static int collision;
static uintptr_t begin, end;

static const char *attach(void *opaque, uintptr_t lo, uintptr_t hi)
{
    (void)opaque;
    if (collision)
        return "native-x64-stack-collision";
    begin = lo;
    end = hi;
    ++registrations;
    return NULL;
}

static void detach(void *opaque)
{
    (void)opaque;
    ++releases;
}

static int refused(const char *reason, const char *expected)
{
    printf("expected=%s actual=%s\n", expected, reason ? reason : "none");
    return reason && !strcmp(reason, expected);
}

static int observe(void *opaque, uint64_t *result)
{
    rl_x64_scalar *s = opaque;
    if (s->sp < begin || s->sp + s->depth > end || *(const uint64_t *)s->sp != s->pc)
        return -1;
    *result = GetCurrentThreadId() != caller ? 43 : 42;
    unsigned mx = 0x5f80;
    unsigned short cw = 0xb7f;
    __asm__ volatile("vzeroall; ldmxcsr %0; fldcw %1; std" : : "m"(mx), "m"(cw) : "cc", "memory");
    return 0;
}

int main(void)
{
    unsigned a, b, c, d;
    __cpuid(1, a, b, c, d);
    if (!(c & bit_AVX) || __get_cpuid_max(0, NULL) < 7) {
        fputs("native-x64-windows-cpu: state witness needs AVX\n", stderr);
        return 70;
    }
    if (!(c & bit_OSXSAVE)) {
        fputs("native-x64-windows-xstate: OSXSAVE unavailable\n", stderr);
        return 70;
    }
    __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
    printf("xcr0=%x\n", a);
    if ((a & 7) != 7) {
        fputs("native-x64-windows-xstate: AVX state disabled\n", stderr);
        return 70;
    }
    __cpuid_count(7, 0, a, b, c, d);
    if (!(b & bit_AVX2)) {
        fputs("native-x64-windows-cpu: state witness needs AVX2\n", stderr);
        return 70;
    }
    caller = GetCurrentThreadId();
    rl_x64_scalar scalar = {.pc = (uintptr_t)stack_resume, .depth = 16, .call = observe,
                            .opaque = &scalar, .attach = attach, .detach = detach, .limit = UINT64_MAX};
    uint32_t status = 0;
    const char *why = run_image((uintptr_t)stack_guest, &scalar, &status);
    printf("guest-thread status=%u reason=%s\n", status, why ? why : "none");
    if (why || status != 43 || !scalar.resumed || registrations != 1 || releases != 1)
        return 1;
    collision = 1;
    if (!refused(run_image((uintptr_t)stack_guest, &scalar, &status), "native-x64-stack-collision"))
        return 2;
    collision = 0;
    scalar.limit = 1;
    if (!refused(run_image((uintptr_t)stack_guest, &scalar, &status), "native-x64-stack-bound"))
        return 3;
    if (!refused(stack_check(0, 65536, 32768, UINT64_MAX, 16), "native-x64-stack-headroom"))
        return 4;
    if (!refused(stack_check(0, 524288, 262144, UINT64_MAX, UINT64_MAX), "native-x64-stack-depth"))
        return 5;
    return registrations != 1 || releases != 1;
}
