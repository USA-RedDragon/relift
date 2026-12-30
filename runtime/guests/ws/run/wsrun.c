/**
 * @file wsrun.c
 * @brief The WonderSwan machine on the device scheduler and the V30MZ layer
 * (wsrun.h): the device, the line event, the interrupt request, the bus
 * speeds, banked dispatch with its stop report, and the sync point.
 */
#include "wsrun.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const rl_guest_desc guest = {.name = "ws", .page_size = 0x1000, .address_bits = 36, .tick_hz = WS_HZ};

const rl_guest_desc *rl_ws_guest(void) { return &guest; }

rl_ws *rl_ws_of(rl_ctx *c)
{
    struct rl_thread *t = rl_common(c)->thread;
    return t ? t->guest : NULL;
}

static uint32_t linear(uint64_t key) { return rl_v30mz_linear((uint16_t)(key >> 16), (uint16_t)key); }

static bool is_entry(uint64_t key) { return (key & ~UINT64_C(0xFFFFFFFF)) == RL_V30MZ_ENTRY; }

static const rl_unit *bank_unit(const rl_ws *h, uint32_t lin)
{
    int b = ws_rom_bank(&h->m, lin);
    return b < 0 ? NULL : h->bank_unit[b];
}

rl_fn rl_ws_find(rl_ws *h, uint64_t key)
{
    if (is_entry(key))
        return h->code ? rl_ws_unit_fn(h->code->entries, key) : NULL;
    uint32_t lin = linear(key);
    if (ws_boot_covers(&h->m, lin))
        return NULL;
    if (lin < WS_SRAM_BASE)
        return rl_ws_iram_find(h->code, h->mem, key);
    if (lin < WS_ROM0_BASE)
        return NULL;
    return rl_ws_unit_fn(bank_unit(h, lin), key);
}

static void where(const rl_ws *h, uint32_t lin, char *buf, size_t n)
{
    if (ws_boot_covers(&h->m, lin)) {
        snprintf(buf, n, "the boot ROM, whose code is not lifted yet");
        return;
    }
    if (lin < WS_SRAM_BASE) {
        snprintf(buf, n, "internal RAM, bytes that no lifted group holds");
        return;
    }
    if (lin < WS_ROM0_BASE) {
        snprintf(buf, n, "cartridge SRAM, which holds no lifted code");
        return;
    }
    long o = ws_rom_offset(&h->m, lin);
    if (o < 0)
        snprintf(buf, n, "a ROM window that maps no image bank");
    else
        snprintf(buf, n, "image offset 0x%lx (bank %ld), not found by discovery", o, o >> 16);
}

static int missed(rl_ctx *c, uint8_t *mem, uint64_t key)
{
    rl_ws *h = rl_ws_of(c);
    uint32_t lin = linear(key);
    rl_miss_info mi = {key, c->pend.pc ? c->pend.pc : RL_SITE_NONE, RL_MISS_JUMP, 0};
    char at[128], what[256];
    if (h)
        where(h, lin, at, sizeof at);
    else
        snprintf(at, sizeof at, "no machine");
    const uint8_t *b = mem + lin;
    snprintf(what, sizeof what, "no lifted code at %04x:%04x (linear 0x%05x, %s), bytes %02x %02x %02x %02x",
             (unsigned)(key >> 16) & 0xFFFFu, (unsigned)key & 0xFFFFu, lin, at, b[0], b[1], b[2], b[3]);
    rl_report_stop(c, "missed code", what, &mi, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

static void dispatched(rl_ws *h, uint64_t key)
{
    if (linear(key) < WS_SRAM_BASE)
        h->stats.iram_dispatches++;
    else
        h->stats.bank_dispatches++;
}

static uint64_t miss_fn(rl_ctx *c, uint8_t *mem)
{
    rl_ws *h = rl_ws_of(c);
    uint64_t key = c->pc;
    rl_fn f = h ? rl_ws_find(h, key) : NULL;
    if (f) {
        dispatched(h, key);
        RL_MUSTTAIL return f(c, mem);
    }
    return (uint64_t)missed(c, mem, key);
}

static rl_fn miss_lookup(rl_ctx *c, uint64_t target)
{
    rl_ws *h = rl_ws_of(c);
    if (!h)
        return NULL;
    c->pc = (uint32_t)target;
    rl_fn f = rl_ws_find(h, target);
    if (!f)
        return miss_fn;
    dispatched(h, target);
    return f;
}

static int redirect(rl_ws *h, rl_ctx *c, uint64_t pc)
{
    h->depth = 0;
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_REDIRECT;
    p->pc = pc;
    p->sp = RL_SP_NONE;
    p->code = 0;
    return RL_PENDING;
}

static bool source_moved(rl_ws *h, uint8_t *mem, uint64_t next, uint32_t info)
{
    if (is_entry(next))
        return false;
    uint32_t lin = linear(next);
    uint32_t src = info >> RL_WS_SYNC_SOURCE_SHIFT;
    if (info & RL_WS_SYNC_BANK) {
        if (lin < WS_ROM0_BASE)
            return false;
        int now = ws_rom_bank(&h->m, lin);
        bool same = !ws_boot_covers(&h->m, lin) && now >= 0 && (uint32_t)now == src;
        if (!same && src < 256u && rl_ws_unit_fn(h->bank_unit[src], next)) {
            h->stats.bank_redirects++;
            return true;
        }
        return false;
    }
    if ((info & RL_WS_SYNC_IRAM) && lin < WS_SRAM_BASE && !rl_ws_iram_holds(h->code, src, mem, next & 0xFFFFFFFFu)) {
        h->stats.iram_redirects++;
        return true;
    }
    return false;
}

int rl_ws_sync(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t info, uint32_t ret)
{
    rl_ws *h = rl_ws_of(c);
    if (!h)
        return rl_guest_fatal(c, "ws", "sync without a machine");
    if (source_moved(h, mem, next, info))
        return redirect(h, c, next);
    uint32_t key = (uint32_t)next;
    switch (info & 3u) {
    case RL_WS_SYNC_CALL:
        if (h->depth == RL_WS_SHADOW_MAX) {
            memmove(h->shadow, h->shadow + 1, (RL_WS_SHADOW_MAX - 1u) * sizeof h->shadow[0]);
            h->depth--;
        }
        h->shadow[h->depth++] = ret;
        break;
    case RL_WS_SYNC_RETURN:
        if (!h->depth || h->shadow[h->depth - 1u] != key) {
            h->stats.return_redirects++;
            return redirect(h, c, next);
        }
        h->depth--;
        break;
    default: break;
    }
    bool take = h->stop || ((c->psw & RL_V30MZ_PSW_IE) && ws_request(&h->m) >= 0);
    if (c->time.budget > 0 && !take)
        return RL_OK;
    uint32_t depth = h->depth;
    if (h->depth < RL_WS_SHADOW_MAX)
        h->shadow[h->depth++] = key;
    int rc = rl_sync(c, mem, next);
    if (rc == RL_OK)
        h->depth = depth;
    return rc;
}

static void repost(rl_ws *h) { rl_sched_post(h->sched, &h->ev, ws_next_event(&h->m)); }

static void dev_catch_up(rl_device *d, uint64_t from, uint64_t to)
{
    (void)from;
    rl_ws *h = d->opaque;
    ws_catch_up(&h->m, to);
}

static uint64_t dev_read(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_ws *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++) {
        uint64_t a = addr + i;
        uint8_t b = a >= RL_V30MZ_PORTS ? ws_port_read(&h->m, (uint16_t)(a - RL_V30MZ_PORTS)) : h->mem[a & 0xFFFFFu];
        v |= (uint64_t)b << (8 * i);
    }
    return v;
}

static void dev_write(rl_device *d, uint64_t addr, uint32_t size, uint64_t value, uint64_t now)
{
    (void)now;
    rl_ws *h = d->opaque;
    for (uint32_t i = 0; i < size; i++) {
        uint64_t a = addr + i;
        uint8_t b = (uint8_t)(value >> (8 * i));
        if (a >= RL_V30MZ_PORTS)
            ws_port_write(&h->m, (uint16_t)(a - RL_V30MZ_PORTS), b);
        else
            ws_rom_write(&h->m, (uint32_t)a, b);
    }
    repost(h);
}

static uint64_t dev_peek(rl_device *d, uint64_t addr, uint32_t size, uint64_t now)
{
    (void)now;
    rl_ws *h = d->opaque;
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; i++) {
        uint64_t a = addr + i;
        uint8_t b = a >= RL_V30MZ_PORTS ? h->m.port[(a - RL_V30MZ_PORTS) & 0xFFu] : h->mem[a & 0xFFFFFu];
        v |= (uint64_t)b << (8 * i);
    }
    return v;
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_ws *h = e->opaque;
    ws_catch_up(&h->m, when);
    repost(h);
}

static int request(void *opaque) { return ws_request(&((rl_ws *)opaque)->m); }

static bool stopping(void *opaque) { return ((rl_ws *)opaque)->stop; }

static void on_irq(void *user)
{
    rl_ws *h = user;
    if (h->ctx)
        rl_v30mz_update(h->ctx);
}

/**
 * coverage: ws/io port.hw_flags
 */
static void speeds(rl_ws *h)
{
    rl_ctx *c = h->ctx;
    if (!c)
        return;
    unsigned rom = (h->m.rom_word ? RL_V30MZ_BUS_WORD : 0u) | (h->m.rom_wait ? 2u : 1u);
    c->mem_speed[0] = RL_V30MZ_BUS_WORD | 1u;
    c->mem_speed[1] = h->m.color ? 1u : 2u;
    for (unsigned i = 2; i < 16u; i++)
        c->mem_speed[i] = (uint8_t)rom;
    c->io_speed[0] = RL_V30MZ_BUS_WORD | 1u;
    c->io_speed[1] = h->m.color ? 1u : 2u;
}

static void on_map(void *user) { speeds(user); }

static void on_frame(void *user, uint64_t frame)
{
    rl_ws *h = user;
    if (h->on_frame && h->on_frame(h, frame))
        h->stop = true;
    if (h->stop && h->cpu) {
        if (h->ctx)
            rl_v30mz_update(h->ctx);
        rl_sched_break(h->cpu);
    }
}

static uint64_t irq_hook(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    rl_ws *h = rl_ws_of(c);
    if (h && h->stop) {
        (void)rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    uint64_t pc = rl_v30mz_irq_hook()(c, mem, next);
    if (h && pc != RL_NO_IRQ)
        h->stats.irqs++;
    return pc;
}

static void boot_regs(rl_ws *h)
{
    rl_ctx *c = h->ctx;
    ws_regs r;
    ws_boot_regs(&h->m, &r);
    c->ax = r.r[0];
    c->cx = r.r[1];
    c->dx = r.r[2];
    c->bx = r.r[3];
    c->sp = r.r[4];
    c->bp = r.r[5];
    c->si = r.r[6];
    c->di = r.r[7];
    c->es = r.es;
    c->cs = r.cs;
    c->ss = r.ss;
    c->ds = r.ds;
    c->psw = r.psw;
}

int rl_ws_init(rl_ws *h, const ws_config *cfg, const rl_ws_code *code)
{
    memset(h, 0, sizeof *h);
    h->code = code;
    h->mem = calloc(1, WS_MEM_SIZE + RL_WS_INSN_MAX);
    if (!h->mem || ws_init(&h->m, h->mem, cfg) != 0)
        goto fail;
    if (code)
        for (uint32_t i = 0; i < code->bank_count; i++)
            if (code->banks[i].bank < 256u)
                h->bank_unit[code->banks[i].bank] = code->banks[i].unit;
    h->m.user = h;
    h->m.on_irq = on_irq;
    h->m.on_frame = on_frame;
    h->m.on_map = on_map;
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->sched || !h->thread)
        goto fail;
    h->thread->guest = h;
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    h->ints = (rl_v30mz_ints){.opaque = h, .request = request, .stopping = stopping};
    if (!h->cpu || rl_v30mz_attach(h->cpu, h->thread, &h->ints) != 0)
        goto fail;
    rl_sched_set_irq(h->cpu, irq_hook);
    h->ctx = h->thread->ctx;
    h->dev = (rl_device){.name = "ws", .catch_up = dev_catch_up, .read = dev_read, .write = dev_write, .opaque = h,
                         .line = RL_LINE_NONE, .peek = dev_peek};
    if (rl_sched_add_device(h->sched, &h->dev) != 0 ||
        rl_sched_map(h->sched, WS_ROM0_BASE, WS_MEM_SIZE - WS_ROM0_BASE, &h->dev, 0) != 0 ||
        rl_sched_map(h->sched, RL_V30MZ_PORTS, 0x10000u, &h->dev, 0) != 0)
        goto fail;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
    if (rl_dispatch_reserve(RL_V30MZ_ENTRY, RL_V30MZ_ENTRY + RL_V30MZ_ENTRIES) != 0)
        goto fail;
    if (code && code->entries && rl_units_register(&code->entries, 1) != 0)
        goto fail;
    rl_v30mz_set_miss(miss_fn);
    rl_v30mz_set_lookup(miss_lookup);
    rl_dispatch_view(h->ctx);
    boot_regs(h);
    speeds(h);
    repost(h);
    return 0;
fail:
    rl_ws_free(h);
    return -1;
}

int rl_ws_run(rl_ws *h)
{
    rl_thread_bind(h->thread);
    rl_dispatch_view(h->ctx);
    rl_sched_run(h->cpu);
    return rl_v30mz_run(h->ctx, h->mem, (uint64_t)h->ctx->cs << 16 | 0x0000u);
}

void rl_ws_free(rl_ws *h)
{
    rl_v30mz_set_miss(NULL);
    rl_v30mz_set_lookup(NULL);
    if (h->sched)
        rl_sched_destroy(h->sched);
    if (h->thread)
        rl_thread_free(h->thread);
    ws_free(&h->m);
    free(h->mem);
    memset(h, 0, sizeof *h);
}
