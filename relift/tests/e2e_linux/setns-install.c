#include <errno.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/sched.h>
#include <sys/stat.h>
#include <sys/syscall.h>

static long call5(long nr, long a, long b, long c, long d, long e)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return nr;
}

#define CALL(n, a, b, c, d, e) call5(SYS_##n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e))

static volatile int release_thread;
static int thread_tid;
static _Alignas(16) unsigned char thread_stack[65536];
extern long spawn(long flags, void *stack, int *ptid, int *ctid, volatile int *gate);

__asm__(".text\n"
        "spawn:\n"
        "mov %rcx,%r10\n"
        "mov $56,%eax\n"
        "syscall\n"
        "test %rax,%rax\n"
        "jnz 2f\n"
        "mov %r8,%rdi\n"
        "1: cmpl $0,(%rdi)\n"
        "jne 3f\n"
        "xor %esi,%esi\n"
        "xor %edx,%edx\n"
        "xor %r10d,%r10d\n"
        "mov $202,%eax\n"
        "syscall\n"
        "jmp 1b\n"
        "2: ret\n"
        "3: xor %edi,%edi\n"
        "mov $60,%eax\n"
        "syscall\n"
        "ud2\n");

static long open_ns(const char *name) { return CALL(openat, AT_FDCWD, name, O_RDONLY | O_CLOEXEC, 0, 0); }
static long enter(long fd, unsigned flags) { return CALL(setns, fd, flags, 0, 0, 0); }

static int effective(struct __user_cap_header_struct *head, struct __user_cap_data_struct data[2], unsigned mask)
{
    data[0].effective = mask;
    return (int)CALL(capset, head, data, 0, 0, 0);
}

static int stale(int lifted, long old, long fresh, unsigned flag)
{
    if (fresh < 0 || enter(fresh, flag) != 0)
        return 1;
    struct stat before, after;
    if (!lifted && (CALL(fstat, old, &before, 0, 0, 0) || CALL(fstat, fresh, &after, 0, 0, 0) || before.st_ino == after.st_ino))
        return 2;
    return enter(old, flag) != (lifted ? -EPERM : 0) ? 3 : 0;
}

static int run(int lifted)
{
    const char *mnt_name = "/proc/self/ns/mnt", *uts_name = "/proc/self/ns/uts";
    long mnt = open_ns(mnt_name), uts = open_ns(uts_name), time = open_ns("/proc/self/ns/time");
    long pid = CALL(getpid, 0, 0, 0, 0, 0);
    long pidfd = CALL(pidfd_open, pid, 0, 0, 0, 0);
    if (mnt < 0 || uts < 0 || time < 0 || pidfd < 0)
        return 80;
    if (enter(mnt, 0) || enter(uts, CLONE_NEWUTS) || enter(time, CLONE_NEWTIME) || enter(pidfd, CLONE_NEWNS))
        return 81;
    struct __user_cap_header_struct head = { .version = _LINUX_CAPABILITY_VERSION_3 };
    struct __user_cap_data_struct data[2];
    if (CALL(capget, &head, data, 0, 0, 0))
        return 82;
    unsigned original = data[0].effective;
    if (!(original & (1u << CAP_SYS_ADMIN)) || !(original & (1u << CAP_SYS_CHROOT)))
        return 83;
    if (effective(&head, data, original & ~(1u << CAP_SYS_CHROOT)))
        return 84;
    if (enter(mnt, 0) != -EPERM)
        return 85;
    if (enter(pidfd, CLONE_NEWNS) != -EPERM || enter(pidfd, CLONE_NEWNS | CLONE_NEWUTS) != -EPERM)
        return 86;
    if (effective(&head, data, original & ~(1u << CAP_SYS_ADMIN)))
        return 87;
    if (enter(mnt, 0) != -EPERM || enter(pidfd, CLONE_NEWNS) != -EPERM || enter(time, 0) != -EPERM)
        return 88;
    if (effective(&head, data, original))
        return 89;
    long flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID;
    if (spawn(flags, thread_stack + sizeof thread_stack, &thread_tid, &thread_tid, &release_thread) <= 0)
        return 90;
    if (enter(mnt, 0) != -EINVAL || enter(pidfd, CLONE_NEWNS) != -EINVAL)
        return 91;
    if (enter(pidfd, CLONE_NEWNS | CLONE_NEWUTS))
        return 92;
    if (enter(time, 0) != -EUSERS || enter(pidfd, CLONE_NEWTIME) != -EUSERS)
        return 93;
    if (effective(&head, data, original & ~(1u << CAP_SYS_ADMIN)))
        return 94;
    if (enter(time, 0) != -EUSERS || enter(pidfd, CLONE_NEWTIME) != -EUSERS)
        return 95;
    if (effective(&head, data, original))
        return 96;
    __atomic_store_n(&release_thread, 1, __ATOMIC_RELEASE);
    CALL(futex, &release_thread, 1, 1, 0, 0);
    for (int tid; (tid = __atomic_load_n(&thread_tid, __ATOMIC_ACQUIRE)); )
        CALL(futex, &thread_tid, 0, tid, 0, 0);
    if (enter(time, 0) || enter(pidfd, CLONE_NEWTIME))
        return 97;
    if (CALL(unshare, CLONE_NEWNS | CLONE_NEWUTS, 0, 0, 0, 0))
        return 98;
    int m = stale(lifted, mnt, open_ns(mnt_name), CLONE_NEWNS);
    if (m)
        return 100 + m;
    int u = stale(lifted, uts, open_ns(uts_name), CLONE_NEWUTS);
    if (u)
        return 104 + u;
    static const char common[] = "setns install checks: ok\n";
    static const char native[] = "native old descriptors rejoined: ok\n";
    static const char guest[] = "guest old descriptors refused: ok\n";
    if (CALL(write, 1, common, sizeof common - 1, 0, 0) != sizeof common - 1)
        return 108;
    return CALL(write, 1, lifted ? guest : native, lifted ? sizeof guest - 1 : sizeof native - 1, 0, 0) < 0 ? 109 : 0;
}

__attribute__((noreturn, used)) static void entry(long argc)
{
    CALL(exit_group, run(argc > 1), 0, 0, 0, 0);
    __builtin_unreachable();
}

__asm__(".text\n.globl _start\n_start:\nmov (%rsp),%rdi\nand $-16,%rsp\ncall entry\nud2\n");