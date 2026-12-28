#if defined(__powerpc__) && !defined(__powerpc64__)
enum { poll = 167, ppoll = 281, ppoll64 = 414, epoll_wait = 238, epoll_pwait = 303, epoll_create1 = 315,
       epoll_ctl = 237, eventfd2 = 314, inotify_init1 = 318, inotify_add = 276, dup = 41, dup2 = 63,
       dup3 = 316, read = 3, write = 4, close = 6, fcntl = 55, openat = 286, quit = 1 };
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
enum { epoll_pwait = 22, epoll_create1 = 20, epoll_ctl = 21, eventfd2 = 19, inotify_init1 = 26, inotify_add = 27,
       dup = 23, dup3 = 24, read = 63, write = 64, close = 57, fcntl = 25, openat = 56, quit = 93 };
#if __riscv_xlen == 32
enum { ppoll64 = 414 };
#else
enum { ppoll64 = 73 };
#endif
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
enum { poll = 7, ppoll = 271, ppoll64 = 271, epoll_wait = 232, epoll_pwait = 281, epoll_create1 = 291,
       epoll_ctl = 233, eventfd2 = 290, inotify_init1 = 294, inotify_add = 254, dup = 32, dup2 = 33,
       dup3 = 292, read = 0, write = 1, close = 3, fcntl = 72, openat = 257, quit = 60 };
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

enum { nonblock = 04000, cloexec = 02000000, pollin = 1, guard = 0x1b2c3d4a, close_range = 436 };
#if defined(__x86_64__)
struct __attribute__((packed)) ep_event { unsigned events; unsigned long long data; };
#else
struct ep_event { unsigned events; unsigned long long data; };
#endif
struct pollfd { int fd; short events, revents; };
_Static_assert(sizeof(struct pollfd) == 8, "pollfd");

static long four(long nr, long a, long b, long c, long d)
{
    return call(nr, a, b, c, d, 0, 0);
}

static int descriptors(void)
{
    long ev = four(eventfd2, 0, nonblock | cloexec, 0, 0);
    if (ev < 0 || four(fcntl, ev, 1, 0, 0) != 1 || four(eventfd2, 0, 0x100, 0, 0) != -22)
        return 81;
    long d = four(dup, ev, 0, 0, 0);
    if (d < 0 || d == ev || four(fcntl, d, 1, 0, 0) != 0)
        return 82;
#if !defined(__riscv)
    if (four(dup2, ev, d, 0, 0) != d || four(dup2, ev, ev, 0, 0) != ev)
        return 83;
#endif
    if (four(dup3, ev, d, cloexec, 0) != d || four(fcntl, d, 1, 0, 0) != 1 ||
        four(dup3, ev, ev, 0, 0) != -22)
        return 84;
    long ep = four(epoll_create1, cloexec, 0, 0, 0);
    const unsigned long long token = 0x123456789abcdef0ULL;
    const struct ep_event request = {1, token};
    if (ep < 0 || four(fcntl, ep, 1, 0, 0) != 1 || four(epoll_ctl, ep, 1, d, (long)&request))
        return 85;
    unsigned long long counter = 7;
    if (four(write, ev, (long)&counter, 8, 0) != 8)
        return 86;
    struct { struct pollfd v[2]; unsigned end; } p = {{{(int)d, pollin, 0}, {-1, pollin, -1}}, guard};
    long long wide[2] = {0, 0};
#if !defined(__riscv)
    long narrow[2] = {0, 0};
    if (four(poll, (long)&p.v, 2, 0, 0) != 1 || p.v[0].revents != pollin || p.v[1].revents || p.end != guard ||
        four(ppoll, (long)&p.v, 2, (long)narrow, 0) != 1 || p.v[0].revents != pollin || p.v[1].revents || p.end != guard)
        return 87;
#endif
    if (four(ppoll64, (long)&p.v, 2, (long)wide, 0) != 1 || p.v[0].revents != pollin || p.v[1].revents || p.end != guard)
        return 88;
    wide[1] = 1000000000;
    if (four(ppoll64, (long)&p.v, 2, (long)wide, 0) != -22)
        return 89;
    struct { struct ep_event event; unsigned end; } out;
    out.end = guard;
#if !defined(__riscv)
    if (four(epoll_wait, ep, (long)&out.event, 1, 0) != 1 || out.event.events != 1 || out.event.data != token || out.end != guard)
        return 90;
#endif
    if (four(epoll_pwait, ep, (long)&out.event, 1, 0) != 1 || out.event.events != 1 || out.event.data != token || out.end != guard)
        return 91;
    counter = ~0ULL;
    if (four(read, d, (long)&counter, 8, 0) != 8 || counter != 7 ||
        four(epoll_pwait, ep, (long)&out.event, 1, 0) != 0 || four(close_range, d, d, 0, 0) ||
        four(read, d, (long)&counter, 8, 0) != -9 || four(read, ev, (long)&counter, 8, 0) != -11 ||
        four(close, ev, 0, 0, 0) || four(close, ep, 0, 0, 0))
        return 92;
    return 0;
}

static int inotify(void)
{
    long infd = four(inotify_init1, nonblock | cloexec, 0, 0, 0);
    if (infd < 0 || four(fcntl, infd, 1, 0, 0) != 1 || four(inotify_init1, 1, 0, 0, 0) != -22)
        return 93;
    static const char dot[] = ".", name[] = "ready";
    struct { unsigned watch, mask, cookie, len; char name[32]; } out;
    if (four(read, infd, (long)&out, sizeof out, 0) != -11)
        return 94;
    long watch = four(inotify_add, infd, (long)dot, 0x100, 0);
    long fd = four(openat, -100, (long)name, 0301, 0600);
    if (watch < 0 || fd < 0 || four(close, fd, 0, 0, 0) ||
        four(read, infd, (long)&out, sizeof out, 0) < (long)(16 + sizeof name) ||
        out.watch != (unsigned)watch || out.mask != 0x100 || out.cookie || out.len < sizeof name)
        return 95;
    for (unsigned i = 0; i < sizeof name; i++)
        if (out.name[i] != name[i])
            return 96;
    return four(close, infd, 0, 0, 0) ? 97 : 0;
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    int rc = descriptors();
    four(quit, rc ? rc : inotify(), 0, 0, 0);
    __builtin_unreachable();
}
