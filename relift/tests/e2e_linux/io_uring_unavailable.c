#if defined(NATIVE_MISSING_RING)
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#endif
#include <errno.h>
#include <stdint.h>
#include <sys/syscall.h>

static long call6(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r10 __asm__("r10") = p3;
    register long r8 __asm__("r8") = p4;
    register long r9 __asm__("r9") = p5;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(p0), "S"(p1), "d"(p2), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return nr;
}

static long run(void)
{
#if defined(NATIVE_MISSING_RING)
    struct sock_filter insns[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_io_uring_setup, 3, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_io_uring_enter, 2, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_io_uring_register, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
    };
    const struct sock_fprog prog = { .len = sizeof insns / sizeof insns[0], .filter = insns };
    if (call6(SYS_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0, 0) ||
        call6(SYS_prctl, PR_SET_SECCOMP, SECCOMP_MODE_FILTER, (long)&prog, 0, 0, 0))
        return 80;
#endif
    static volatile uint64_t params[15];
    if (call6(SYS_io_uring_setup, 4, (long)params, 0, 0, 0, 0) != -ENOSYS)
        return 1;
    if (call6(SYS_io_uring_enter, -1, 0, 1, 0, 0, 0) != -ENOSYS)
        return 2;
    if (call6(SYS_io_uring_register, -1, 0, 0, 0, 0, 0) != -ENOSYS)
        return 3;
    for (unsigned i = 0; i < sizeof params / sizeof params[0]; ++i)
        if (params[i])
            return 4;
    static const char fallback[] = "ring unavailable; synchronous fallback\n";
    return call6(SYS_write, 1, (long)fallback, sizeof fallback - 1, 0, 0, 0) == sizeof fallback - 1 ? 0 : 5;
}

__attribute__((noreturn, force_align_arg_pointer)) void _start(void)
{
    call6(SYS_exit, run(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
