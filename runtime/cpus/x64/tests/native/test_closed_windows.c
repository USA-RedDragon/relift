#include "../../windows/closed_windows.c"

static DWORD caller;
extern void stack_guest(void), stack_resume(void);
__asm__(".text\n.globl stack_guest\nstack_guest:\n"
        "push %rax\n call rl_x64_closed_scalar\n"
        ".globl stack_resume\nstack_resume:\n"
        "pop %rcx\n mov %eax,%edi\n jmp rl_x64_closed_exit\n");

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
    return 0;
}

int main(void)
{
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
