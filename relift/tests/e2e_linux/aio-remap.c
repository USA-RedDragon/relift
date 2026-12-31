#define ASYNC_POLL
#define _start unused_poll_entry
#include "aio-lifetime.c"
#undef _start

static long record[17];

static long probe_partial_move(void)
{
    long id = 0;
    if (call(206, 512, (long)&id, 0, 0, 0, 0))
        finish(189);
    const long bytes = (32L + 32L * ((const unsigned *)id)[1] + 4095) & -4096L;
    long dst = call(9, 0, bytes, 3, 34, -1, 0);
    if (dst < 0 || bytes <= 4096)
        finish(190);
    long moved = call(25, id, 4096, 4096, 3, dst, 0);
    if (call(207, moved == dst ? dst : id, 0, 0, 0, 0, 0))
        finish(191);
    return moved == dst ? 1 : moved;
}

__attribute__((noreturn)) void _start(void)
{
    if (call(206, 256, (long)&ctx, 0, 0, 0, 0) || call(293, (long)pipefd, 0, 0, 0, 0, 0))
        finish(181);
    poll_req.fd = pipefd[0];
    poll_req.counter = call(290, 0, 2048, 0, 0, 0, 0);
    if (poll_req.counter < 0 || call(209, ctx, 1, (long)list, 0, 0, 0) != 1)
        finish(182);
    const long page = 4096;
    const unsigned *ring = (const unsigned *)ctx;
    long bytes = (32L + 32L * ring[1] + page - 1) & -page;
    if (bytes < 2 * page)
        finish(183);
    long dst = call(9, 0, bytes * 3, 3, 34, -1, 0);
    if (dst < 0)
        finish(184);
    *(volatile long *)dst = 0x2f6e6169;
    long src = ctx, len = bytes, new_len = bytes, flags = 3;
#if REMAP_CASE == 1
    len = new_len = page;
#elif REMAP_CASE == 2
    src += page;
    len = new_len = page;
#elif REMAP_CASE == 3
    if (call(10, ctx + page, page, 1, 0, 0, 0))
        finish(185);
#elif REMAP_CASE == 4
    flags |= 4;
#elif REMAP_CASE == 5
    new_len += page;
#elif REMAP_CASE == 6
    if (call(10, ctx, page, 1, 0, 0, 0))
        finish(186);
    len = new_len = page;
#elif REMAP_CASE == 7
    new_len = page;
#endif
    long moved = call(25, src, len, new_len, flags, dst, 0);
    record[0] = moved == dst ? 1 : moved;
    unsigned char state = 0;
    record[12] = call(27, ctx, page, (long)&state, 0, 0, 0);
    record[13] = call(27, ctx + page, page, (long)&state, 0, 0, 0);
    record[14] = call(27, dst, page, (long)&state, 0, 0, 0);
    if (!record[14] && moved != dst)
        record[15] = *(volatile long *)dst;
    struct poll_entry { int fd; short events, result; } notifier = { poll_req.counter, 1, 0 };
    release();
    if (call(7, (long)&notifier, 1, 1000, 0, 0, 0) != 1)
        finish(187);
    const long zero[2] = {0, 0};
    record[1] = call(208, ctx, 0, 1, (long)event, (long)zero, 0);
    record[2] = event[0];
    event[0] = 0;
    record[3] = call(208, dst, 0, 1, (long)event, (long)zero, 0);
    record[4] = event[0];
    record[5] = event[2];
    record[6] = counter(poll_req.counter);
    record[7] = call(207, dst, 0, 0, 0, 0, 0);
    record[8] = call(207, ctx, 0, 0, 0, 0, 0);
    record[9] = call(27, ctx, page, (long)&state, 0, 0, 0);
    record[10] = call(27, ctx + page, page, (long)&state, 0, 0, 0);
    record[11] = call(27, dst + bytes, page, (long)&state, 0, 0, 0);
    record[16] = probe_partial_move();
    if (call(1, 1, (long)record, sizeof record, 0, 0, 0) != sizeof record)
        finish(188);
    finish(0);
}
