/**
 * @file spu.c
 * @brief SPU side of spu_sync: blocks on its inbound mailbox for a seed, DMAs a
 * block in, checksums and transforms it, DMAs it out, adds SPU_ITERS to the
 * shared counter line with getllar/putllc retry loops, publishes the local
 * store address of its reply, blocks on a second mailbox word and exits with
 * a status built from both words and a value the PPU wrote into its local
 * store. MIT, see NOTICE.md.
 */

#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <stdint.h>
#include <sys/spu_thread.h>

#define BLOCK 4096
#define SPU_ITERS 1000

struct reply {
    uint32_t sum;
    uint32_t seed;
    uint32_t done;
    uint32_t mul;
};

static uint8_t buf[BLOCK] __attribute__((aligned(128)));
static uint32_t line[32] __attribute__((aligned(128)));
static volatile struct reply rep __attribute__((aligned(16)));
static uint32_t where[4] __attribute__((aligned(16)));

static void wait_tag(void)
{
    mfc_write_tag_mask(1);
    mfc_read_tag_status_all();
}

int main(uint64_t in_ea, uint64_t out_ea, uint64_t counter_ea)
{
    uint64_t where_ea = out_ea + BLOCK;
    uint32_t seed = spu_read_in_mbox();
    uint32_t sum = 0;
    unsigned i, n;

    mfc_get(buf, in_ea, BLOCK, 0, 0, 0);
    wait_tag();
    for (i = 0; i < BLOCK; i++) {
        sum = sum * 31u + buf[i];
        buf[i] ^= (uint8_t)seed;
    }
    mfc_put(buf, out_ea, BLOCK, 0, 0, 0);
    wait_tag();

    for (n = 0; n < SPU_ITERS; n++) {
        do {
            mfc_getllar(line, counter_ea, 0, 0);
            mfc_read_atomic_status();
            line[0]++;
            mfc_putllc(line, counter_ea, 0, 0);
        } while (mfc_read_atomic_status() & MFC_PUTLLC_STATUS);
    }

    rep.sum = sum;
    rep.seed = seed;
    rep.done = 1;
    where[0] = (uint32_t)(uintptr_t)&rep;
    mfc_put(where, where_ea, 16, 0, 0, 0);
    wait_tag();

    seed = spu_read_in_mbox();
    spu_thread_exit((int)(sum ^ rep.mul ^ seed));
    return 0;
}