/** @file card_checks.c
 * @brief Count raw-conflict inspections in the real BIOS file transfer code.
 * Uses ELF link wrapping only for the inspection counter. The guest-side
 * SIO/BIOS integration and IRQ dispatch are tested by bu.exe instead.
 */
#include "ps1run.h"
#include "ps1_int.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static rl_ps1_run run;
static rl_ctx ctx;
static uint8_t image[RL_PS1_CARD_SIZE], replacement[RL_PS1_CARD_SIZE];
static unsigned checks, spans, event_spec, hw_spec;

rl_ps1_run *rl_ps1_run_current(void) { return &run; }
void ps1_kernel_enable_card_irq(rl_ctx *c) { (void)c; }

void ps1_kernel_signal(rl_ctx *c, uint8_t *mem, uint32_t cls, uint32_t spec)
{
    (void)c;
    (void)mem;
    if (cls == 0xF0000011u)
        event_spec = spec;
    if (cls == 0xF4000001u)
        hw_spec = spec;
}

bool __real_rl_ps1_card_raw_changed(const rl_ps1 *m, uint32_t slot, uint32_t sector, uint32_t count, uint64_t since);

bool __wrap_rl_ps1_card_raw_changed(const rl_ps1 *m, uint32_t slot, uint32_t sector, uint32_t count, uint64_t since)
{
    ++checks;
    spans += count;
    return __real_rl_ps1_card_raw_changed(m, slot, sector, count, since);
}

static int call(uint32_t fn, uint32_t a, uint32_t b, uint32_t count)
{
    ctx.r[4] = a;
    ctx.r[5] = b;
    ctx.r[6] = count;
    event_spec = hw_spec = 0;
    assert(ps1_kernel_card_call(&ctx, rl_ps1_ram(run.m), 'B', fn));
    return (int)ctx.r[2];
}

static unsigned report(const char *label)
{
    printf("%s: %u checks, %u sectors\n", label, checks, spans);
    return checks;
}

enum { PATH = 0x1000, BUF = 0x2000, CAPACITY = 15 * 8192 };

/* The reviewer's raw replacement sequence, with the epoch forced to the
 * otherwise unreachable boundary while the old descriptor is in use. */
static bool wrap_rejects_stale(bool async)
{
    rl_ps1 *m = rl_ps1_create();
    assert(m);
    run = (rl_ps1_run){.m = m};
    ctx.machine = m;
    rl_ps1_card_format(image);
    rl_ps1_set_card(m, 0, image);
    assert(call(0x4B, 0, 0, 0) == 1);
    uint8_t *ram = rl_ps1_ram(m);
    memcpy(ram + PATH, "bu00:OLD", sizeof "bu00:OLD");
    int fd = call(0x32, PATH, 0x10203, 0);
    assert(fd >= 3 && call(0x36, (uint32_t)fd, 0, 0) == fd);
    uint8_t data[128];
    memset(data, 0x39, sizeof data);
    assert(rl_ps1_card_write_sector(m, 0, 64, data));
    m->sio.card[0].raw_generation = UINT64_MAX;
    fd = call(0x32, PATH, async ? 0x8003 : 3, 0);
    assert(fd >= 3);
    memset(ram + BUF, 0x7A, sizeof data);
    if (async)
        assert(call(0x35, (uint32_t)fd, BUF, sizeof data) == 0 && !event_spec && !hw_spec);
    data[0] = 0x55;
    assert(rl_ps1_card_write_sector(m, 0, 64, data));
    assert(rl_ps1_card_write_sector(m, 0, 1, image + 128));
    memcpy(replacement, image, sizeof replacement);
    int ret = 0;
    if (async) {
        ++m->vblanks;
        ps1_kernel_card_vblank(&ctx, ram);
    } else {
        ret = call(0x35, (uint32_t)fd, BUF, sizeof data);
    }
    bool intact = memcmp(image, replacement, sizeof replacement) == 0;
    printf("wrap %s: result %d, events %x/%x, image %s\n", async ? "queued" : "sync",
           ret, event_spec, hw_spec, intact ? "unchanged" : "changed");
    rl_ps1_destroy(m);
    return intact && event_spec == 0x100 && (async ? hw_spec == 0x100 : ret == -1 && !hw_spec);
}

int main(void)
{
    rl_ps1 *m = rl_ps1_create();
    assert(m);
    run.m = m;
    ctx.machine = m;
    rl_ps1_card_format(image);
    rl_ps1_set_card(m, 0, image);
    assert(call(0x4B, 0, 0, 0) == 1);
    uint8_t *ram = rl_ps1_ram(m);
    memcpy(ram + PATH, "bu00:MULTI", sizeof "bu00:MULTI");
    int fd = call(0x32, PATH, 0xF0203, 0);
    assert(fd >= 3);
    assert(call(0x34, (uint32_t)fd, BUF, 128) == 128 && event_spec == 4);
    unsigned steady_read = report("128-byte sync read before raw activity");

    const uint8_t source[128] = {0x25};
    assert(rl_ps1_card_write_sector(m, 0, 50, source)); /* Outside the file chain. */
    checks = spans = 0;
    assert(call(0x34, (uint32_t)fd, BUF, 128) == 128 && event_spec == 4);
    unsigned recheck = report("first sync read after raw activity");
    checks = spans = 0;
    assert(call(0x34, (uint32_t)fd, BUF, 128) == 128 && event_spec == 4);
    unsigned cached_read = report("second sync read after raw activity");

    assert(call(0x36, (uint32_t)fd, 0, 0) == fd);
    fd = call(0x32, PATH, 0x8003, 0);
    assert(fd >= 3);
    memset(ram + BUF, 0x6C, CAPACITY);
    checks = spans = 0;
    assert(call(0x35, (uint32_t)fd, BUF, CAPACITY) == 0 && !event_spec);
    ++m->vblanks;
    ps1_kernel_card_vblank(&ctx, ram);
    unsigned steady_write = report("full queued write before raw activity");
    assert(event_spec == 4 && image[8192] == 0x6C && image[RL_PS1_CARD_SIZE - 1] == 0x6C);

    /* Identical raw directory writes invalidate the descriptor but are not
     * content changes, so they must not advance the persistence counter. */
    uint64_t writes = rl_ps1_card_writes(m, 0);
    assert(rl_ps1_card_write_sector(m, 0, 1, image + 128));
    assert(rl_ps1_card_writes(m, 0) == writes);
    rl_ps1_destroy(m);
    bool sync_wrap = wrap_rejects_stale(false);
    bool async_wrap = wrap_rejects_stale(true);
    return steady_read || !recheck || cached_read || steady_write || !sync_wrap || !async_wrap;
}
