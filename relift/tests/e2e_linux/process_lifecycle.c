#if defined(__powerpc__) && !defined(__powerpc64__)
enum { fork_nr = 2, waitpid_nr = 7, clone_nr = 120, wait4_nr = 114, child_exit = 1, quit = 234 };
static long call(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r0 __asm__("r0") = nr;
    register long r3 __asm__("r3") = p0;
    register long r4 __asm__("r4") = p1;
    register long r5 __asm__("r5") = p2;
    register long r6 __asm__("r6") = p3;
    register long r7 __asm__("r7") = p4;
    register long r8 __asm__("r8") = p5;
    __asm__ volatile("sc\n\tbns 1f\n\tneg 3,3\n1:" : "+r"(r3), "+r"(r0) : "r"(r4), "r"(r5), "r"(r6), "r"(r7), "r"(r8) : "cr0", "memory");
    return r3;
}
#elif defined(__riscv)
enum { clone_nr = 220, waitid_nr = 95, wait4_nr = 260, child_exit = 93, quit = 94 };
static long call(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long a0 __asm__("a0") = p0;
    register long a1 __asm__("a1") = p1;
    register long a2 __asm__("a2") = p2;
    register long a3 __asm__("a3") = p3;
    register long a4 __asm__("a4") = p4;
    register long a5 __asm__("a5") = p5;
    register long a7 __asm__("a7") = nr;
    __asm__ volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
}
#elif defined(__x86_64__)
enum { fork_nr = 57, clone_nr = 56, wait4_nr = 61, waitid_nr = 247, child_exit = 60, quit = 231 };
static long call(long nr, long p0, long p1, long p2, long p3, long p4, long p5)
{
    register long r10 __asm__("r10") = p3;
    register long r8 __asm__("r8") = p4;
    register long r9 __asm__("r9") = p5;
    long result;
    __asm__ volatile("syscall" : "=a"(result) : "a"(nr), "D"(p0), "S"(p1), "d"(p2), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return result;
}
#endif

enum { sigchld = 17, p_pid = 1, wnohang = 1, wexited = 4, wnowait = 0x1000000, guard = 0x1234abcd };

static long four(long nr, long a, long b, long c, long d)
{
    return call(nr, a, b, c, d, 0, 0);
}

static long spawn(long nr, long flags, int child_code)
{
    long pid = four(nr, flags, 0, 0, 0);
    if (!pid) {
        four(child_exit, child_code, 0, 0, 0);
        __builtin_unreachable();
    }
    return pid;
}

#if defined(__x86_64__) || (defined(__riscv) && __riscv_xlen == 32)
static int wait_info(long pid, unsigned child_code)
{
    enum { union_offset = sizeof(long) / sizeof(int) == 2 ? 4 : 3 };
    struct { unsigned word[32]; unsigned end; } info;
    info.end = guard;
    const long where = (long)&info.word;
    if (four(waitid_nr, p_pid, pid, where, wnowait) != -22)
        return 159;
    if (four(waitid_nr, p_pid, pid, where, wexited | wnowait) || info.word[0] != sigchld || info.word[1] ||
        info.word[2] != 1 || info.word[union_offset] != (unsigned)pid ||
        info.word[union_offset + 2] != child_code || info.end != guard)
        return 160;
    if (four(waitid_nr, p_pid, pid, where, wexited) || info.word[0] != sigchld || info.word[2] != 1 ||
        info.word[union_offset] != (unsigned)pid || info.word[union_offset + 2] != child_code || info.end != guard ||
        four(waitid_nr, p_pid, pid, where, wexited | wnohang) != -10)
        return 161;
    return 0;
}
#endif

static int lifecycle(void)
{
    long pid = spawn(clone_nr, sigchld, 37);
    if (pid < 1)
        return 162;
#if defined(__powerpc__)
    struct { int value; unsigned end; } status;
    status.end = guard;
    if (four(waitpid_nr, pid, (long)&status, 0, 0) != pid || status.value != 37 * 256 || status.end != guard ||
        four(waitpid_nr, pid, (long)&status, wnohang, 0) != -10)
        return 163;
#elif defined(__x86_64__) || __riscv_xlen == 32
    int result = wait_info(pid, 37);
    if (result)
        return result;
#else
    struct { int value; unsigned end; } clone_status;
    clone_status.end = guard;
    if (four(wait4_nr, pid, (long)&clone_status, 0, 0) != pid || clone_status.value != 37 * 256 ||
        clone_status.end != guard || four(wait4_nr, pid, (long)&clone_status, wnohang, 0) != -10)
        return 163;
#endif
#if !defined(__riscv) || __riscv_xlen == 64
#if defined(__riscv)
    pid = spawn(clone_nr, sigchld, 41);
#else
    pid = spawn(fork_nr, 0, 41);
#endif
    if (pid < 1)
        return 164;
#if !defined(__powerpc__)
    struct { int value; unsigned end; } status;
    status.end = guard;
#endif
#if !defined(__riscv)
    struct { long fields[18]; unsigned end; } ru;
    ru.end = guard;
    long usage = (long)&ru;
#else
    long usage = 0;
#endif
    if (four(wait4_nr, pid, (long)&status, 0, usage) != pid || status.value != 41 * 256 || status.end != guard ||
        four(wait4_nr, pid, (long)&status, wnohang, usage) != -10)
        return 165;
#if !defined(__riscv)
    if (ru.fields[0] < 0 || ru.fields[1] < 0 || ru.fields[1] >= 1000000 ||
        ru.fields[2] < 0 || ru.fields[3] < 0 || ru.fields[3] >= 1000000 || ru.end != guard)
        return 166;
#endif
#endif
    return 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    four(quit, lifecycle(), 0, 0, 0);
    __builtin_unreachable();
}
