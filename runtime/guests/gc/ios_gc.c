/** @file ios_gc.c
 * @brief Connect the Hollywood mailbox to the IOS instance for this Broadway machine. */
#include "ios.h"
#include "gc_int.h"
#include "hollywood.h"
#include "wii_settings.h"
#include <relift/settings.h>

static uint8_t *map(void *ctx, uint32_t addr, size_t n)
{
    return rl_gc_ram(ctx, addr, n);
}
static bool reply(void *ctx, uint32_t addr)
{
    return rl_gc_ipc_reply(ctx, addr);
}
static bool ack(void *ctx)
{
    return rl_gc_ipc_ack(ctx);
}
static bool read_disc(void *ctx, uint64_t offset, void *out, uint32_t n)
{
    return rl_gc_disc_read(ctx, offset, out, n);
}
static uint64_t ticks(void *ctx)
{
    const rl_gc *m = ctx;
    return m->now;
}
static uint64_t next(void *user) { return rl_ios_next(user); }
static uint64_t milliseconds(void *ctx)
{
    const rl_gc *m = ctx;
    return m->now / (RL_WII_BUS_HZ / 4 / 1000);
}

bool rl_wii_ios_init(rl_gc *m)
{
    if (m->model != RL_GC_WII || m->ios)
        return false;
    /* Declared before IOS reads debug.ios_trace, not at the first NAND access. */
    rl_wii_declare_settings();

    bool wide = rl_setting_bool("system.widescreen");
    rl_ios_bus bus = {.ctx = m, .widescreen = wide, .map = map, .reply = reply, .ack = ack,
                      .milliseconds = milliseconds, .ticks = ticks};
    if (m->di.file)
        bus.read_disc = read_disc;
    m->ios = rl_ios_create(bus);
    if (!m->ios)
        return false;
    rl_gc_set_widescreen(m, wide);
    rl_gc_ipc_bind(m, m->ios, rl_ios_request, rl_ios_poll);
    rl_gc_ipc_bind_next(m, m->ios, next);
    return true;
}

void rl_wii_ios_destroy(rl_gc *m)
{
    if (m->ios) {
        rl_gc_ipc_bind(m, NULL, NULL, NULL);
        rl_gc_ipc_bind_next(m, NULL, NULL);
        rl_ios_free(m->ios);
        m->ios = NULL;
    }
}
