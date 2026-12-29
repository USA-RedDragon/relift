#if defined(__powerpc__) && !defined(__powerpc64__)
enum { sock = 326, pair = 333, bind = 327, listen = 329, accept = 330, connect = 328,
       sockname = 331, peername = 332, sendto = 335, recvfrom = 337, setopt = 339, getopt = 340,
       shutdown = 338, sendmsg = 341, recvmsg = 342, accept4 = 344, close = 6, quit = 1 };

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
enum { sock = 198, pair = 199, bind = 200, listen = 201, accept = 202, connect = 203,
       sockname = 204, peername = 205, sendto = 206, recvfrom = 207, setopt = 208, getopt = 209,
       shutdown = 210, sendmsg = 211, recvmsg = 212, accept4 = 242, sendmmsg = 269, close = 57, quit = 93 };
#if __riscv_xlen == 32
enum { recvmmsg = 417 };
#else
enum { recvmmsg = 243 };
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
enum { sock = 41, pair = 53, bind = 49, listen = 50, accept = 43, connect = 42,
       sockname = 51, peername = 52, sendto = 44, recvfrom = 45, setopt = 54, getopt = 55,
       shutdown = 48, sendmsg = 46, recvmsg = 47, accept4 = 288, sendmmsg = 307, recvmmsg = 299, close = 3, quit = 60 };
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

enum { af_unix = 1, af_inet = 2, stream = 1, dgram = 2, sol_socket = 1, so_type = 3,
       so_reuseaddr = 2, cloexec = 02000000, nonblock = 04000, dontwait = 0x40 };

struct iov { void *base; unsigned long length; };
struct msg {
    void *name;
    unsigned namelen;
    struct iov *iov;
    unsigned long iovlen;
    void *control;
    unsigned long controllen;
    int flags;
};
struct mmsg { struct msg header; unsigned length; };
struct addr4 { unsigned short family; unsigned char port[2], ip[4], pad[8]; };

_Static_assert(sizeof(struct addr4) == 16, "sockaddr_in");
_Static_assert(sizeof(struct mmsg) == (sizeof(long) == 8 ? 64 : 32), "mmsghdr");

static int datagrams(void)
{
    struct { int fds[2], guard; } p = {{-1, -1}, 0x12345678};
    if (call(pair, af_unix, dgram | cloexec | nonblock, 0, (long)p.fds, 0, 0) ||
        p.fds[0] < 0 || p.fds[1] < 0 || p.fds[0] == p.fds[1] || p.guard != 0x12345678)
        return 101;
    int left = p.fds[0], right = p.fds[1];
    char src[] = "abc", dst[4] = {0, 0, 0, 'g'};
    if (call(sendto, left, (long)src, 3, 0, 0, 0) != 3 ||
        call(recvfrom, right, (long)dst, 3, dontwait, 0, 0) != 3 ||
        dst[0] != 'a' || dst[1] != 'b' || dst[2] != 'c' || dst[3] != 'g')
        return 102;
    struct iov from[2] = {{src, 1}, {src + 1, 2}}, to[2] = {{dst, 2}, {dst + 2, 1}};
    struct msg out = {.iov = from, .iovlen = 2}, in = {.iov = to, .iovlen = 2};
    src[1] = 'd';
    if (call(sendmsg, left, (long)&out, 0, 0, 0, 0) != 3 ||
        call(recvmsg, right, (long)&in, dontwait, 0, 0, 0) != 3 ||
        dst[0] != 'a' || dst[1] != 'd' || dst[2] != 'c' || dst[3] != 'g' || in.flags)
        return 103;
    struct iov short_recv = {dst, 1};
    struct { struct msg header; unsigned guard; } trunc = {
        {.iov = &short_recv, .iovlen = 1}, 0xa1b2c3d4,
    };
    if (call(sendmsg, left, (long)&out, 0, 0, 0, 0) != 3 ||
        call(recvmsg, right, (long)&trunc.header, dontwait, 0, 0, 0) != 1 ||
        trunc.header.flags != 0x20 || trunc.guard != 0xa1b2c3d4 || dst[0] != 'a')
        return 114;
#if !defined(__powerpc__)
    struct iov sendv[2] = {{src, 1}, {src + 1, 2}}, recvv[2] = {{dst, 1}, {dst + 1, 2}};
    struct mmsg tx[2] = {{{.iov = &sendv[0], .iovlen = 1}, 99}, {{.iov = &sendv[1], .iovlen = 1}, 99}};
    struct { struct mmsg msg[2]; unsigned guard; } rx = {
        {{{.iov = &recvv[0], .iovlen = 1}, 99}, {{.iov = &recvv[1], .iovlen = 1}, 99}}, 0x87654321,
    };
    struct { long long sec, nsec; } timeout = {1, 0};
    timeout.nsec = 1000000000;
    if (call(recvmmsg, right, (long)rx.msg, 2, dontwait, (long)&timeout, 0) != -22)
        return 115;
    timeout.nsec = 0;
    src[0] = 'm'; src[1] = 's'; src[2] = 'g';
    if (call(sendmmsg, left, (long)tx, 2, 0, 0, 0) != 2 || tx[0].length != 1 || tx[1].length != 2 ||
        call(recvmmsg, right, (long)rx.msg, 2, dontwait, (long)&timeout, 0) != 2 ||
        rx.msg[0].length != 1 || rx.msg[1].length != 2 || rx.guard != 0x87654321 ||
        dst[0] != 'm' || dst[1] != 's' || dst[2] != 'g' || dst[3] != 'g')
        return 104;
#endif
    if (call(recvfrom, right, (long)dst, 3, dontwait, 0, 0) != -11 ||
        call(close, left, 0, 0, 0, 0, 0) || call(close, right, 0, 0, 0, 0, 0))
        return 105;
    return 0;
}

static int streams(void)
{
    long server = call(sock, af_inet, stream | cloexec, 0, 0, 0, 0);
    if (server < 0)
        return 106;
    int opt = 1;
    unsigned olen = sizeof opt;
    if (call(setopt, server, sol_socket, so_reuseaddr, (long)&opt, olen, 0) ||
        call(getopt, server, sol_socket, so_type, (long)&opt, (long)&olen, 0) || opt != stream || olen != sizeof opt)
        return 107;
    struct addr4 local = { .family = af_inet, .ip = {127, 0, 0, 1} };
    unsigned len = sizeof local;
    if (call(bind, server, (long)&local, len, 0, 0, 0) || call(listen, server, 2, 0, 0, 0, 0) ||
        call(sockname, server, (long)&local, (long)&len, 0, 0, 0) || len != sizeof local ||
        local.family != af_inet || !(local.port[0] | local.port[1]))
        return 108;
    for (int i = 0; i < 2; i++) {
        long client = call(sock, af_inet, stream | cloexec, 0, 0, 0, 0);
        if (client < 0 || call(connect, client, (long)&local, len, 0, 0, 0))
            return 109;
        struct addr4 peer;
        unsigned plen = sizeof peer;
        long fd = i ? call(accept4, server, (long)&peer, (long)&plen, cloexec | nonblock, 0, 0)
                    : call(accept, server, (long)&peer, (long)&plen, 0, 0, 0);
        if (fd < 0 || plen != sizeof peer || peer.family != af_inet || peer.ip[0] != 127 || peer.ip[3] != 1)
            return 110;
        if (call(peername, client, (long)&peer, (long)&plen, 0, 0, 0) || plen != sizeof peer ||
            peer.family != af_inet || peer.port[0] != local.port[0] || peer.port[1] != local.port[1])
            return 111;
        char value = 'X';
        if (call(shutdown, client, 1, 0, 0, 0, 0) || call(recvfrom, fd, (long)&value, 1, 0, 0, 0) ||
            value != 'X' || call(close, fd, 0, 0, 0, 0, 0) || call(close, client, 0, 0, 0, 0, 0))
            return 112;
    }
    return call(close, server, 0, 0, 0, 0, 0) ? 113 : 0;
}

#if !defined(__powerpc__)
#if defined(__riscv)
enum { fcntl_nr = 25, clock_nr = __riscv_xlen == 32 ? 403 : 113 };
#else
enum { fcntl_nr = 72, clock_nr = 228 };
#endif

enum { cmsg_cloexec = 0x40000000, ctrunc = 8, rcvtimeo_new = 66 };
struct rights { unsigned long len; int level, type, fd; };
struct stamp { long long sec, sub; };
_Static_assert(sizeof(struct rights) == (sizeof(long) == 8 ? 24 : 16), "CMSG_SPACE");

static int rights_and_timeout(void)
{
    int p[2], q[2];
    if (call(pair, af_unix, dgram, 0, (long)p, 0, 0) || call(pair, af_unix, dgram, 0, (long)q, 0, 0))
        return 141;
    struct stamp tv = {0, 30000}, readback = {0, 0}, before, after;
    unsigned size = sizeof tv;
    if (call(setopt, p[1], sol_socket, rcvtimeo_new, (long)&tv, sizeof tv, 0) ||
        call(getopt, p[1], sol_socket, rcvtimeo_new, (long)&readback, (long)&size, 0) ||
        size != sizeof tv || readback.sec || readback.sub < tv.sub)
        return 142;
    char send = 'a', got = 'b';
    struct iov src = {&send, 1}, dst = {&got, 1};
    struct rights pass = {sizeof(long) + 12, sol_socket, 1, q[0]};
    struct { struct rights data; unsigned guard; } result = {{0, 0, 0, -1}, 0x12345678};
    struct mmsg tx = {{.iov = &src, .iovlen = 1, .control = &pass, .controllen = sizeof pass}, 99};
    struct mmsg rx = {{.iov = &dst, .iovlen = 1, .control = &result.data, .controllen = sizeof pass}, 99};
    struct stamp timeout = {1, 0};
    if (call(clock_nr, 1, (long)&before, 0, 0, 0, 0) ||
        call(recvmmsg, p[1], (long)&rx, 1, 0, (long)&timeout, 0) != -11 ||
        call(clock_nr, 1, (long)&after, 0, 0, 0, 0) || rx.length != 99 || got != 'b' ||
        (after.sec - before.sec) * 1000000000LL + after.sub - before.sub < 10000000)
        return 143;
    if (call(sendmsg, p[0], (long)&tx.header, 0, 0, 0, 0) != 1)
        return 144;
    rx.header.controllen = sizeof(long) + 8;
    if (call(recvmsg, p[1], (long)&rx.header, 0, 0, 0, 0) != 1 || got != 'a' ||
        rx.header.controllen || rx.header.flags != ctrunc || result.data.fd != -1)
        return 145;
    for (int batch = 0; batch < 2; ++batch) {
        rx.header.controllen = sizeof pass;
        rx.header.flags = -1;
        result.data.fd = -1;
        send = 'k' + batch;
        int flags = batch ? 0 : cmsg_cloexec;
        long sent = batch ? call(sendmmsg, p[0], (long)&tx, 1, 0, 0, 0)
                          : call(sendmsg, p[0], (long)&tx.header, 0, 0, 0, 0);
        if (sent != 1 || (batch && tx.length != 1))
            return 146;
        long n = batch ? call(recvmmsg, p[1], (long)&rx, 1, flags, (long)&timeout, 0)
                       : call(recvmsg, p[1], (long)&rx.header, flags, 0, 0, 0);
        int fd = result.data.fd;
        if (n != 1 || (batch && rx.length != 1) || got != send || rx.header.controllen != sizeof pass ||
            result.data.len != pass.len || result.data.level != sol_socket || result.data.type != 1 ||
            result.guard != 0x12345678 || fd < 0 || fd == q[0] || call(fcntl_nr, fd, 1, 0, 0, 0, 0) != !batch)
            return 147;
        if (rx.header.flags != flags)
            return 148;
        got = 0;
        if (call(sendto, fd, (long)&send, 1, 0, 0, 0) != 1 ||
            call(recvfrom, q[1], (long)&got, 1, dontwait, 0, 0) != 1 || got != send ||
            call(close, fd, 0, 0, 0, 0, 0))
            return 149;
    }
    for (int i = 0; i < 2; ++i)
        if (call(close, p[i], 0, 0, 0, 0, 0) || call(close, q[i], 0, 0, 0, 0, 0))
            return 150;
    return 0;
}

static int ipv6(void)
{
    struct addr6 { unsigned short family, port; unsigned flow; unsigned char ip[16]; unsigned scope; };
    struct addr6 local = {.family = 10, .ip = {[15] = 1}}, peer;
    unsigned len = sizeof local;
    long fd = call(sock, 10, dgram | cloexec, 0, 0, 0, 0);
    if (fd < 0 || call(bind, fd, (long)&local, len, 0, 0, 0) ||
        call(sockname, fd, (long)&local, (long)&len, 0, 0, 0) || len != 28 || !local.port ||
        local.family != 10 || local.ip[15] != 1)
        return 151;
    for (int i = 0; i < 15; ++i)
        if (local.ip[i])
            return 152;
    char byte = 0;
    if (call(sendto, fd, (long)"6", 1, 0, (long)&local, len) != 1 ||
        call(recvfrom, fd, (long)&byte, 1, dontwait, (long)&peer, (long)&len) != 1 ||
        len != 28 || peer.family != 10 || peer.port != local.port || peer.ip[15] != 1 || byte != '6')
        return 153;
    return call(close, fd, 0, 0, 0, 0, 0) ? 154 : 0;
}
#endif

static int run(void)
{
#if defined(__riscv)
    static const unsigned short ids[] = {sock, pair, bind, listen, accept, connect, sockname, peername, sendto,
        recvfrom, setopt, getopt, shutdown, sendmsg, recvmsg, accept4, sendmmsg, recvmmsg};
    unsigned absent = 0;
    for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++)
        absent += call(ids[i], -1, 0, 0, 0, 0, 0) == -38;
    if (absent)
        return 120 + absent;
#endif
    int rc = datagrams();
#if !defined(__powerpc__)
    if (!rc)
        rc = ipv6();
    if (!rc)
        rc = rights_and_timeout();
#endif
    return rc ? rc : streams();
}

#if defined(__x86_64__)
__attribute__((force_align_arg_pointer))
#endif
__attribute__((noreturn)) void _start(void)
{
    call(quit, run(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
