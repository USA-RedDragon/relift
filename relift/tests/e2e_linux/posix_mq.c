#if defined(__powerpc__) && !defined(__powerpc64__)
enum { openq = 262, unlinkq, sendq = 418, recvq, notify = 266, attr = 267, pid = 20, closefd = 6, quit = 1 };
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
enum { openq = 180, unlinkq, sendq = __riscv_xlen == 32 ? 418 : 182, recvq, notify = 184, attr, pid = 172, closefd = 57, quit = 93 };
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
enum { openq = 240, unlinkq, sendq, recvq, notify, attr, pid = 39, closefd = 3, quit = 60 };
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
enum { create = 64, excl = 128, nonblock = 2048, rw = 2 };
static char name[] = "relift-mq-00000000";
static long input[8] = { 0, 3, 8 };
static long output[9];
static struct {
    long value;
    int signo, kind;
    char rest[56 - sizeof(long)];
} ev;
_Static_assert(sizeof ev == 64, "sigevent");
static unsigned char buf[9];
static unsigned priority[2] = { 0, 0x76543210 };
static long fd;

static long queue(long flags, long attrs)
{
    return call(openq, (long)name, flags, 0600, attrs, 0, 0);
}

static long change(long set, long get)
{
    return call(attr, fd, set, get, 0, 0, 0);
}

static int snapshot(long *set, long flags, long count)
{
    for (int i = 0; i < 9; i++)
        output[i] = 0x4567;
    if (change((long)set, (long)output))
        return 0;
    return output[0] == flags && output[1] == 3 && output[2] == 8 && output[3] == count &&
           !output[4] && !output[5] && !output[6] && !output[7] && output[8] == 0x4567;
}

static int transfer(long send, long recv, long expired, long invalid, long future)
{
    long data = (long)buf, prio = (long)priority;
    if (call(send, fd, data, 1, 0, invalid, 0) != -22 || call(recv, fd, data, 8, prio, invalid, 0) != -22 ||
        call(send, fd, data, 1, 0, 1, 0) != -14 || call(recv, fd, data, 8, prio, 1, 0) != -14)
        return 21;
    if (call(send, -1, data, 1, 0, 0, 0) != -9 || call(recv, -1, data, 8, 0, 0, 0) != -9 ||
        call(send, fd, data, 1, 32768, 0, 0) != -22 || call(send, fd, data, 9, 0, 0, 0) != -90 ||
        call(recv, fd, data, 7, prio, 0, 0) != -90 || call(send, fd, 1, 1, 0, 0, 0) != -14)
        return 22;
    if (call(recv, fd, data, 8, prio, expired, 0) != -110)
        return 23;
    if (call(send, fd, (long)"abc", 3, 1, expired, 0) || call(send, fd, (long)"X", 1, 32767, future, 0) ||
        call(send, fd, (long)"Y", 1, 32767, 0, 0) || !snapshot(0, 0, 3))
        return 24;
    if (call(send, fd, data, 1, 2, expired, 0) != -110)
        return 25;
    input[0] = nonblock;
    if (!snapshot(input, 0, 3) || call(send, fd, data, 1, 2, 0, 0) != -11)
        return 26;
    buf[1] = buf[8] = 0xa5;
    if (call(recv, fd, data, 8, prio, future, 0) != 1 || buf[0] != 'X' || buf[1] != 0xa5 || priority[0] != 32767 ||
        priority[1] != 0x76543210 || call(recv, fd, data, 8, 0, 0, 0) != 1 || buf[0] != 'Y')
        return 27;
    if (call(recv, fd, data, 8, prio, expired, 0) != 3 || buf[0] != 'a' || buf[1] != 'b' || buf[2] != 'c' ||
        buf[8] != 0xa5 || priority[0] != 1 || call(recv, fd, data, 8, 0, 0, 0) != -11)
        return 28;
    if (call(send, fd, 0, 0, 0, 0, 0) || call(recv, fd, data, 8, prio, 0, 0) || priority[0])
        return 29;
    if (call(send, fd, data, 1, 0, 0, 0) || call(recv, fd, 1, 8, 0, 0, 0) != -14 ||
        call(send, fd, data, 1, 0, 0, 0) || call(recv, fd, data, 8, 1, 0, 0) != -14)
        return 30;
    input[0] = 0;
    return snapshot(input, nonblock, 0) && snapshot(0, 0, 0) ? 0 : 31;
}

static long registration(long event)
{
    return call(notify, fd, event, 0, 0, 0, 0);
}

static int check(void)
{
    long nm = (long)name;
    unsigned id = call(pid, 0, 0, 0, 0, 0, 0);
    for (int i = 0; i < 8; i++, id >>= 4)
        name[10 + i] = 'a' + (id & 15);
    if (queue(rw, 0) != -2 || call(unlinkq, nm, 0, 0, 0, 0, 0) != -2)
        return 1;
    if (call(openq, 1, 0, 0, 0, 0, 0) != -14 || call(unlinkq, 1, 0, 0, 0, 0, 0) != -14 ||
        call(openq, (long)"/bad", 0, 0, 0, 0, 0) != -13 || call(unlinkq, (long)"/bad", 0, 0, 0, 0, 0) != -13)
        return 2;
    input[1] = -1;
    if (queue(create | rw, 1) != -14 || queue(create | rw, (long)input) != -22)
        return 3;
    input[1] = 3;
    fd = queue(create | excl | rw, (long)input);
    if (fd < 0)
        return 4;
    long ro = queue(nonblock, 0), wo = queue(nonblock | 1, 0);
    long dup = queue(create | excl | rw, 0);
    if (call(unlinkq, nm, 0, 0, 0, 0, 0) || queue(rw, 0) != -2 || call(unlinkq, nm, 0, 0, 0, 0, 0) != -2)
        return 5;
    if (ro < 0 || wo < 0 || dup != -17 || call(sendq, ro, (long)buf, 1, 0, 0, 0) != -9 ||
        call(recvq, wo, (long)buf, 8, 0, 0, 0) != -9)
        return 6;
    input[0] = 1;
    if (change((long)input, 0) != -22 || change(1, 0) != -14 || change(0, 1) != -14 ||
        call(attr, -1, 0, 0, 0, 0, 0) != -9 || change(0, 0) || !snapshot(0, 0, 0))
        return 7;
    ev.kind = 5;
    if (registration(1) != -14 || registration((long)&ev) != -22 || call(notify, -1, 0, 0, 0, 0, 0) != -9)
        return 8;
    ev.kind = 1;
    if (registration((long)&ev) || registration((long)&ev) != -16 || registration(0))
        return 9;
    ev.kind = 0;
    ev.signo = 65;
    if (registration((long)&ev) != -22)
        return 10;
    ev.signo = 0;
    if (registration((long)&ev))
        return 11;
    static long long expired[2] = { 1, 42 }, invalid[2] = { 0, 1000000000 }, future[2] = { 0x100000001LL, 42 };
    int rc = transfer(sendq, recvq, (long)expired, (long)invalid, (long)future);
    if (rc)
        return rc;
    if (registration((long)&ev) || registration(0))
        return 12;
#if defined(__powerpc__)
    static int old[4] = { 1, 42, -1, -1 }, bad[4] = { 0, 1000000000, 0, 0 }, later[4] = { 2147483647, 4, -1, -1 };
    rc = transfer(264, 265, (long)old, (long)bad, (long)later);
    if (rc)
        return 40 + rc;
#endif
    return call(closefd, ro, 0, 0, 0, 0, 0) || call(closefd, wo, 0, 0, 0, 0, 0) || call(closefd, fd, 0, 0, 0, 0, 0) ? 13 : 0;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
