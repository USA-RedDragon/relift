#if defined(__mips__)
enum { stream = 2, dgram = 1, sol = 65535, reuse = 4, type = 0x1008, nb = 128 };
#if _MIPS_SIM == _ABIO32
enum { sock = 4183, pair = 4184, bind_nr = 4169, listen_nr = 4174, connect_nr = 4170,
       accept_nr = 4168, accept4_nr = 4334, put = 4180, take = 4176, send_nr = 4178, recv_nr = 4175,
       local = 4172, peer = 4171, set = 4181, get = 4173, shut = 4182, quit = 4001 };
#else
#if _MIPS_SIM == _ABIN32
#define BASE 6000
#else
#define BASE 5000
#endif
enum { sock = BASE + 40, pair = BASE + 52, bind_nr = BASE + 48, listen_nr = BASE + 49,
       connect_nr = BASE + 41, accept_nr = BASE + 42, accept4_nr = BASE == 6000 ? 6297 : 5293,
       put = BASE + 43, take = BASE + 44, send_nr = put, recv_nr = take, local = BASE + 50,
       peer = BASE + 51, set = BASE + 53, get = BASE + 54, shut = BASE + 47, quit = BASE + 58 };
#endif
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long v0 __asm__("$2") = nr;
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
#if _MIPS_SIM == _ABIO32
    __asm__ volatile("addiu $sp,$sp,-32\n\tsw %5,16($sp)\n\tsw %6,20($sp)\n\tsyscall\n\taddiu $sp,$sp,32"
                     : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(e), "r"(f) : "memory");
#else
    register long a4 __asm__("$8") = e, a5 __asm__("$9") = f;
    __asm__ volatile("syscall" : "+r"(v0), "+r"(a3) : "r"(a0), "r"(a1), "r"(a2), "r"(a4), "r"(a5) : "memory");
#endif
    return a3 ? -v0 : v0;
}
#else
enum { stream = 1, dgram = 2, sol = 1, reuse = 2, type = 3, nb = 2048 };
enum { sock = 41, pair = 53, bind_nr = 49, listen_nr = 50, connect_nr = 42, accept_nr = 43,
       accept4_nr = 288, put = 44, take = 45, send_nr = put, recv_nr = take, local = 51,
       peer = 52, set = 54, get = 55, shut = 48, quit = 60 };
static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return nr;
}
#endif

struct address {
    unsigned short family, port;
    unsigned flow;
    unsigned char ip[16];
    unsigned scope, guard;
};

static struct address server = { .family = 10, .ip = { [15] = 1 }, .guard = 71 }, source, dest;
static unsigned length, value, data[2];
static int sv[2];

static int options(long fd, unsigned kind)
{
    value = 1;
    length = 4;
    if (call(set, fd, sol, reuse, (long)&value, 4, 0))
        return 1;
    value = 0;
    if (call(get, fd, sol, reuse, (long)&value, (long)&length, 0) || length != 4 || value != 1)
        return 2;
    return call(get, fd, sol, type, (long)&value, (long)&length, 0) || length != 4 || value != kind;
}

static int local6(long fd, long nr, struct address *out)
{
    out->guard = 79;
    length = 28;
    if (call(nr, fd, (long)out, (long)&length, 0, 0, 0) || length != 28 || out->guard != 79 ||
        out->family != 10 || !out->port || out->scope || out->ip[15] != 1)
        return 1;
    for (long i = 0; i < 15; ++i)
        if (out->ip[i])
            return 2;
    return 0;
}

static int check(void)
{
    if (call(pair, 1, dgram | nb, 0, (long)sv, 0, 0) || options(sv[0], dgram))
        return 1;
    if (call(send_nr, sv[0], (long)"abc", 3, 0, 0, 0) != 3 ||
        call(recv_nr, sv[1], (long)data, 2, 0, 0, 0) != 2 || ((char *)data)[1] != 'b' ||
        call(recv_nr, sv[1], (long)data, 4, 0, 0, 0) != -11)
        return 2;
    long udp = call(sock, 10, dgram | nb, 0, 0, 0, 0);
    if (udp < 0 || options(udp, dgram) || call(bind_nr, udp, (long)&server, 28, 0, 0, 0) ||
        local6(udp, local, &dest))
        return 3;
    length = 28;
    source.guard = 67;
    if (call(put, udp, (long)"udp", 3, 0, (long)&dest, 28) != 3 ||
        call(take, udp, (long)data, 4, 0, (long)&source, (long)&length) != 3 ||
        source.guard != 67 || length != 28 || source.port != dest.port || source.family != 10 ||
        source.ip[15] != 1 || ((char *)data)[2] != 'p')
        return 4;
    long listener = call(sock, 10, stream, 0, 0, 0, 0);
    if (listener < 0 || options(listener, stream) || call(bind_nr, listener, (long)&server, 28, 0, 0, 0) ||
        call(listen_nr, listener, 2, 0, 0, 0, 0) || local6(listener, local, &dest))
        return 5;
    for (long i = 0; i < 2; ++i) {
        long client = call(sock, 10, stream, 0, 0, 0, 0);
        if (client < 0 || call(connect_nr, client, (long)&dest, 28, 0, 0, 0) ||
            local6(client, peer, &source) || source.port != dest.port)
            return 6;
        length = 28;
        long fd = call(i ? accept4_nr : accept_nr, listener, (long)&source, (long)&length, i ? 0x80000 : 0, 0, 0);
        if (fd < 0 || length != 28 || source.family != 10 || source.ip[15] != 1 || options(fd, stream))
            return 7;
        if (call(shut, client, 1, 0, 0, 0, 0) || call(take, fd, (long)data, 4, 0, 0, 0))
            return 8;
    }
    return 0;
}

__attribute__((noreturn)) void _start(void)
{
    call(quit, check(), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}
