typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef unsigned long uptr;

#if defined(__x86_64__)
enum { NR_write = 1, NR_close = 3, NR_mmap = 9, NR_mprotect = 10, NR_munmap = 11, NR_yield = 24, NR_clone = 56, NR_exit = 60, NR_wait4 = 61, NR_exit_group = 231 };
static long raw(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "+a"(nr) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return nr;
}
__asm__(".text\n.globl _start\n_start:\nmov %rsp,%rdi\nand $-16,%rsp\ncall boot\nud2\n");
__asm__(".text\n.globl start_thread\n.type start_thread,@function\nstart_thread:\nmov %rdi,%rsi\nmov $0x50f00,%edi\nxor %edx,%edx\nxor %r10d,%r10d\nxor %r8d,%r8d\nmov $56,%eax\nsyscall\ntest %rax,%rax\njnz 1f\ncall thread_body\nud2\n1: ret\n.size start_thread,.-start_thread\n");
#elif defined(__aarch64__)
enum { NR_write = 64, NR_close = 57, NR_mmap = 222, NR_mprotect = 226, NR_munmap = 215, NR_yield = 124, NR_clone = 220, NR_exit = 93, NR_wait4 = 260, NR_exit_group = 94 };
static long raw(long nr, long a, long b, long c, long d, long e, long f)
{
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory");
    return x0;
}
__asm__(".text\n.globl _start\n_start:\nmov x0,sp\nbl boot\nbrk #0\n");
__asm__(".text\n.globl start_thread\n.type start_thread,%function\nstart_thread:\nmov x1,x0\nmovz x0,#0x0f00\nmovk x0,#5,lsl #16\nmov x2,#0\nmov x3,#0\nmov x4,#0\nmov x8,#220\nsvc #0\ncbnz x0,1f\nbl thread_body\nbrk #0\n1: ret\n.size start_thread,.-start_thread\n");
#endif

#if defined(__x86_64__)
enum { NR_dup = 32 };
#elif defined(__aarch64__)
enum { NR_dup = 23 };
#endif

extern long start_thread(void *stack);

#define CALL(n, a, b, c, d, e, f) raw(NR_##n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))
enum { NR_setup = 425, NR_enter = 426, NR_register = 427, PROBE = 8, GETEVENTS = 1, SHARED = 1, POPULATE = 0x8000,
       READ_WRITE = 3, RING_CQ = 0x08000000, RING_SQES = 0x10000000, BADF = 9, NOMEM = 12, FAULT = 14, INVAL = 22, NOSYS = 38,
       NOTSUP = 95, NODROP = 2, OP_SUPPORTED = 1, SIGCHLD = 17 };

struct sq_offsets { u32 head, tail, mask, entries, flags, dropped, array, resv; u64 addr; };
struct cq_offsets { u32 head, tail, mask, entries, overflow, cqes, flags, resv; u64 addr; };
struct params { u32 sq_entries, cq_entries, flags, cpu, idle, features, wq_fd, resv[3]; struct sq_offsets sq; struct cq_offsets cq; };
struct sqe { u8 opcode, flags; u16 ioprio; int fd; u64 off, addr; u32 len, rw_flags; u64 data, pad[3]; };
struct cqe { u64 data; int res; u32 flags; };
struct probe_op { u8 op, resv; u16 flags; u32 pad; };
struct probe { u8 last_op, len; u16 resv; u32 pad[3]; struct probe_op ops[16]; };
_Static_assert(sizeof(struct params) == 120 && sizeof(struct sqe) == 64 && sizeof(struct cqe) == 16, "io_uring UAPI layouts");

static u32 get(u8 *base, u32 off) { return __atomic_load_n((u32 *)(base + off), __ATOMIC_ACQUIRE); }
static void put(u8 *base, u32 off, u32 v) { __atomic_store_n((u32 *)(base + off), v, __ATOMIC_RELEASE); }
static long enter(long fd, u32 submit, u32 min, u32 flags) { return CALL(enter, fd, submit, min, flags, 0, 0); }

static void queue(u8 *sq, struct sqe *sqes, const struct params *p, u8 op, u64 data)
{
    u32 tail = get(sq, p->sq.tail), spot = tail & get(sq, p->sq.mask);
    struct sqe *e = &sqes[spot];
    e->opcode = op;
    e->data = data;
    put(sq, p->sq.array + 4 * spot, spot);
    put(sq, p->sq.tail, tail + 1);
}

static struct {
    u8 *sq, *cq;
    struct sqe *sqes;
    const struct params *p;
    u32 ready, failed;
} worker;
static u8 thread_stack[65536] __attribute__((aligned(16)));

__attribute__((used, noreturn)) static void thread_body(void)
{
    struct cqe *cqes = (struct cqe *)(worker.cq + worker.p->cq.cqes);
    for (u32 i = 0; i < 64; ++i) {
        queue(worker.sq, worker.sqes, worker.p, 0, 0x21230000ull + i);
        unsigned turn = 0;
        while (get(worker.cq, worker.p->cq.tail) != i + 1 && ++turn < 100000)
            CALL(yield, 0, 0, 0, 0, 0, 0);
        if (turn == 100000) {
            __atomic_store_n(&worker.failed, 1, __ATOMIC_RELEASE);
            break;
        }
        const struct cqe e = cqes[i & (worker.p->cq_entries - 1)];
        if (e.data != 0x21230000ull + i || e.res || e.flags) {
            __atomic_store_n(&worker.failed, 1, __ATOMIC_RELEASE);
            break;
        }
        put(worker.cq, worker.p->cq.head, i + 1);
    }
    __atomic_store_n(&worker.ready, 1, __ATOMIC_RELEASE);
    CALL(exit, 0, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

static int concurrent_ring(void)
{
    struct params p = { 0 };
    long fd = CALL(setup, 2, &p, 0, 0, 0, 0);
    if (fd < 0)
        return 100;
    u32 slen = p.sq.array + p.sq_entries * 4, clen = p.cq.cqes + p.cq_entries * 16, elen = p.sq_entries * 64;
    long sm = CALL(mmap, 0, slen, READ_WRITE, SHARED, fd, 0);
    long cm = CALL(mmap, 0, clen, READ_WRITE, SHARED, fd, RING_CQ);
    long em = CALL(mmap, 0, elen, READ_WRITE, SHARED, fd, RING_SQES);
    if (sm < 0 || cm < 0 || em < 0)
        return 101;
    worker.sq = (u8 *)sm;
    worker.cq = (u8 *)cm;
    worker.sqes = (struct sqe *)em;
    worker.p = &p;
    if (start_thread(thread_stack + sizeof thread_stack) < 0)
        return 102;
    for (u32 i = 0; i < 64; ++i) {
        unsigned turn = 0;
        while (get(worker.sq, p.sq.tail) != i + 1 && ++turn < 100000)
            CALL(yield, 0, 0, 0, 0, 0, 0);
        if (turn == 100000 || enter(fd, 1, 0, 0) != 1)
            return 103;
    }
    unsigned turn = 0;
    while (!__atomic_load_n(&worker.ready, __ATOMIC_ACQUIRE) && ++turn < 100000)
        CALL(yield, 0, 0, 0, 0, 0, 0);
    if (turn == 100000 || __atomic_load_n(&worker.failed, __ATOMIC_ACQUIRE) || get(worker.cq, p.cq.overflow))
        return 105;
    return CALL(close, fd, 0, 0, 0, 0, 0) ? 106 : 0;
}

static int fork_ring(void)
{
    struct params p = { 0 };
    long original = CALL(setup, 4, &p, 0, 0, 0, 0);
    if (original < 0)
        return 141;
    long fd = CALL(dup, original, 0, 0, 0, 0, 0);
    if (fd < 0 || CALL(close, original, 0, 0, 0, 0, 0))
        return 142;
    u32 slen = p.sq.array + p.sq_entries * 4, clen = p.cq.cqes + p.cq_entries * 16, elen = p.sq_entries * 64;
    long sm = CALL(mmap, 0, slen, READ_WRITE, SHARED, fd, 0);
    long cm = CALL(mmap, 0, clen, READ_WRITE, SHARED, fd, RING_CQ);
    long em = CALL(mmap, 0, elen, READ_WRITE, SHARED, fd, RING_SQES);
    if (sm < 0 || cm < 0 || em < 0)
        return 143;
    u8 *sq = (u8 *)sm, *cq = (u8 *)cm;
    struct sqe *sqes = (struct sqe *)em;
    struct cqe *cqes = (struct cqe *)(cq + p.cq.cqes);
    for (u32 i = 0; i < 2; ++i) {
        u64 marker = 0x18ba7033ull + i;
        queue(sq, sqes, &p, 0, marker);
        long child = CALL(clone, SIGCHLD, 0, 0, 0, 0, 0);
        if (child < 0)
            return 144;
        if (!child) {
            long consumed = enter(fd, 1, 0, 0);
            int rc = consumed == 0 || consumed == 1 ? (int)consumed : 145;
            if (CALL(close, fd, 0, 0, 0, 0, 0) || CALL(munmap, sq, slen, 0, 0, 0, 0) ||
                CALL(munmap, cq, clen, 0, 0, 0, 0) || CALL(munmap, sqes, elen, 0, 0, 0, 0))
                rc = 146;
            CALL(exit_group, rc, 0, 0, 0, 0, 0);
            __builtin_unreachable();
        }
        long consumed = i ? enter(fd, 1, 0, 0) : 0;
        int status = -1;
        if (CALL(wait4, child, &status, 0, 0, 0, 0) != child || (status != 0 && status != 256))
            return 147;
        if (!i && (status != 256 || enter(fd, 1, 0, 0) != 0))
            return 148;
        if (i && (consumed < 0 || consumed + (status >> 8) != 1))
            return 149;
        if (get(sq, p.sq.head) != i + 1 || get(cq, p.cq.tail) != i + 1 ||
            cqes[i].data != marker || cqes[i].res || cqes[i].flags)
            return 150;
        put(cq, p.cq.head, i + 1);
    }
    if (CALL(close, fd, 0, 0, 0, 0, 0) || get(cq, p.cq.tail) != 2 ||
        CALL(munmap, sq, slen, 0, 0, 0, 0) || CALL(munmap, cq, clen, 0, 0, 0, 0) ||
        CALL(munmap, sqes, elen, 0, 0, 0, 0))
        return 151;
    static const char done[] = "io_uring shared fork: ok\n";
    return CALL(write, 1, done, sizeof done - 1, 0, 0, 0) == sizeof done - 1 ? 0 : 152;
}

static int run(int mode)
{
    if (mode == 'f')
        return fork_ring();
    struct params p = { 0 };
    if (mode == 'd') {
        if (CALL(setup, 4, &p, 0, 0, 0, 0) != -NOSYS || enter(-1, 0, 0, 0) != -NOSYS ||
            CALL(register, -1, PROBE, 0, 0, 0, 0) != -NOSYS)
            return 69;
        static const char done[] = "io_uring unavailable by default: ok\n";
        return CALL(write, 1, done, sizeof done - 1, 0, 0, 0) == sizeof done - 1 ? 0 : 70;
    }
    long fd = CALL(setup, 4, &p, 0, 0, 0, 0);
    if (fd < 0)
        return fd == -NOSYS ? 71 : 72;
    if (p.sq_entries != 4 || p.cq_entries != 8 || p.flags)
        return 73;
    struct params limit = { 0 };
    if (CALL(setup, 0, &limit, 0, 0, 0, 0) != -INVAL || CALL(setup, 32769, &limit, 0, 0, 0, 0) != -INVAL)
        return 96;
    long maxfd = CALL(setup, 32768, &limit, 0, 0, 0, 0);
    if (!mode && maxfd == -NOMEM) {
        static const char note[] = "native io_uring_setup(32768): ENOMEM; maximum allocation unavailable\n";
        if (CALL(write, 2, note, sizeof note - 1, 0, 0, 0) != sizeof note - 1)
            return 97;
    } else if (maxfd < 0 || limit.sq_entries != 32768 || limit.cq_entries != 65536 || CALL(close, maxfd, 0, 0, 0, 0, 0)) {
        return 97;
    }
    struct params invalid = { .flags = 1u << 31 };
    if (CALL(setup, 4, &invalid, 0, 0, 0, 0) != -INVAL || CALL(setup, 4, 1, 0, 0, 0, 0) != -FAULT ||
        enter(-1, 0, 0, 0) != -BADF)
        return 74;
    struct probe probe = { 0 };
    if (CALL(register, fd, PROBE, &probe, 16, 0, 0) || !probe.len || probe.ops[0].op || !(probe.ops[0].flags & OP_SUPPORTED))
        return 75;
    if (!p.features)
        for (unsigned i = 1; i < probe.len; ++i)
            if (probe.ops[i].flags & OP_SUPPORTED)
                return 76;
    u32 slen = p.sq.array + p.sq_entries * 4, clen = p.cq.cqes + p.cq_entries * 16, elen = p.sq_entries * 64;
    long sm = CALL(mmap, 0, slen, READ_WRITE, SHARED | POPULATE, fd, 0);
    long cm = CALL(mmap, 0, clen, READ_WRITE, SHARED | POPULATE, fd, RING_CQ);
    long em = CALL(mmap, 0, elen, READ_WRITE, SHARED | POPULATE, fd, RING_SQES);
    if (sm < 0 || cm < 0 || em < 0)
        return 80;
    u8 *sq = (u8 *)sm, *cq = (u8 *)cm;
    struct sqe *sqes = (struct sqe *)em;
    struct cqe *cqes = (struct cqe *)(cq + p.cq.cqes);
    if (get(sq, p.sq.entries) != 4 || get(sq, p.sq.mask) != 3 || get(cq, p.cq.entries) != 8 || get(cq, p.cq.mask) != 7)
        return 81;
    if (mode == 'e' && (p.features || enter(fd, 0, 1, GETEVENTS) != -NOTSUP ||
                        CALL(register, fd, 0, 0, 0, 0, 0) != -INVAL ||
                        CALL(mmap, 0, 4096, READ_WRITE, SHARED, fd, 4096) != -INVAL))
        return 98;
    queue(sq, sqes, &p, 0, 0x147b4f02a211ull);
    if (CALL(mprotect, sq, slen, 0, 0, 0, 0) || enter(fd, 1, 1, GETEVENTS) != 1 ||
        CALL(mprotect, sq, slen, READ_WRITE, 0, 0, 0))
        return 82;
    if (get(sq, p.sq.head) != 1 || get(cq, p.cq.tail) != 1 || cqes[0].res || cqes[0].flags || cqes[0].data != 0x147b4f02a211ull)
        return 83;
    long child = CALL(clone, SIGCHLD, 0, 0, 0, 0, 0);
    if (child < 0)
        return 84;
    if (!child) {
        int ok = get(sq, p.sq.head) == 1 && get(cq, p.cq.tail) == 1 && sqes[0].data == cqes[0].data;
        CALL(exit_group, ok ? 0 : 85, 0, 0, 0, 0, 0);
        __builtin_unreachable();
    }
    int status = -1;
    if (CALL(wait4, child, &status, 0, 0, 0, 0) != child || status)
        return 86;
    put(cq, p.cq.head, 1);
    for (unsigned i = 0; i < 8; ++i) {
        queue(sq, sqes, &p, 0, 100 + i);
        if (enter(fd, 1, 0, 0) != 1)
            return 87;
    }
    queue(sq, sqes, &p, 0, 108);
    if (enter(fd, 1, 0, 0) != 1 || get(cq, p.cq.tail) != 9 || cqes[1].data != 100)
        return 88;
    if (!(p.features & NODROP) && get(cq, p.cq.overflow) != 1)
        return 89;
    put(cq, p.cq.head, 9);
    queue(sq, sqes, &p, 0, 200);
    if (CALL(munmap, sqes, elen, 0, 0, 0, 0) || enter(fd, 1, 1, GETEVENTS) != 1)
        return 90;
    u32 tail = get(cq, p.cq.tail);
    if (tail <= 9 || cqes[(tail - 1) & 7].data != 200)
        return 91;
    if (mode == 'e') {
        struct params q = { 0 };
        long other = CALL(setup, 1, &q, 0, 0, 0, 0);
        if (other < 0)
            return 110;
        long os = CALL(mmap, 0, 4096, READ_WRITE, SHARED, other, 0);
        long oc = CALL(mmap, 0, 4096, READ_WRITE, SHARED, other, RING_CQ);
        long oe = CALL(mmap, 0, 4096, READ_WRITE, SHARED, other, RING_SQES);
        if (os < 0 || oc < 0 || oe < 0)
            return 111;
        queue((u8 *)os, (struct sqe *)oe, &q, 0xff, 201);
        if (enter(other, 1, 1, GETEVENTS) != 1 || get((u8 *)oc, q.cq.tail) != 1 ||
            ((struct cqe *)((u8 *)oc + q.cq.cqes))[0].res != -INVAL)
            return 112;
        if (CALL(close, other, 0, 0, 0, 0, 0))
            return 113;
    }
    if (CALL(close, fd, 0, 0, 0, 0, 0))
        return 94;
    if (get(cq, p.cq.entries) != 8)
        return 95;
    if (CALL(munmap, cq, clen, 0, 0, 0, 0) || CALL(munmap, sq, slen, 0, 0, 0, 0))
        return 92;
    int threaded = concurrent_ring();
    if (threaded)
        return threaded;
    static const char done[] = "io_uring ring lifecycle: ok\n";
    return CALL(write, 1, done, sizeof done - 1, 0, 0, 0) == sizeof done - 1 ? 0 : 93;
}

__attribute__((used, noreturn)) static void boot(uptr *stack)
{
    const char *const *env = (const char *const *)(stack + stack[0] + 2);
    for (; *env; ++env) {
        static const char hidden[] = "RELIFT_TEST_LINUX_IO_URING=";
        const char *e = *env, *s = hidden;
        while (*s && *s == *e) {
            ++s;
            ++e;
        }
        if (!*s) {
            CALL(exit_group, 67, 0, 0, 0, 0, 0);
            __builtin_unreachable();
        }
    }
    CALL(exit_group, run(stack[0] > 1 ? *(const char *)stack[2] : 0), 0, 0, 0, 0, 0);
    __builtin_unreachable();
}