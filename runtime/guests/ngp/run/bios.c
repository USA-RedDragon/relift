/**
 * @file bios.c
 * @brief The Neo Geo Pocket BIOS in C: the boot state at the cartridge's
 * entry, the system call table at 0xFFFE00 and the interrupt vector table at
 * 0xFFFF00, each address of which is a C function in the dispatch table.
 *
 * Sources: the SNK developer notes (ngpcspec.txt on devrs.com) for the
 * system call names, the system work at 0x6F80, the user interrupt vectors
 * at 0x6FB8, the boot state (interrupts off, VBlank at level 4) and the
 * header; the SDK's SYSTEM.INC for the call numbers and the work bits. The
 * call registers are inferred from public disassembly of cartridge code: the
 * call number in RW3, the result in RA3, the flash chip in RA3 and the block
 * in RB3, the byte count in 256-byte units in RBC3, the source in XHL3 and
 * the chip offset in XDE3.
 */
#include "ngprun.h"
#include "sysfont.h"

#include <string.h>

#include "core.h"
#include "tlcs900h.h"

#define CALL_CLOCKS 64u

static uint32_t ld32(const uint8_t *mem, uint32_t a)
{
    return (uint32_t)mem[a] | (uint32_t)mem[a + 1u] << 8 | (uint32_t)mem[a + 2u] << 16 | (uint32_t)mem[a + 3u] << 24;
}

static void st32(uint8_t *mem, uint32_t a, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        mem[a + i] = (uint8_t)(v >> (8 * i));
}

static uint64_t now_of(rl_ngp *h) { return rl_sched_now(h->cpu); }

static void io_write(rl_ngp *h, uint8_t a, uint8_t v) { ngp_io_write(&h->m, a, v, now_of(h)); }

static void kge_write(rl_ngp *h, uint32_t a, uint8_t v) { ngp_bus_write(&h->m, a, v, now_of(h), true); }

static uint8_t reg8(const rl_ctx *c, unsigned i, unsigned byte) { return (uint8_t)(rl_tlcs900h_bank(c, 3, i) >> (8 * byte)); }

static void set_ra3(rl_ctx *c, uint8_t v)
{
    uint32_t x = rl_tlcs900h_bank(c, 3, 0);
    rl_tlcs900h_set_bank(c, 3, 0, (x & ~0xFFu) | v);
}

static void set_rwa3(rl_ctx *c, uint16_t v)
{
    uint32_t x = rl_tlcs900h_bank(c, 3, 0);
    rl_tlcs900h_set_bank(c, 3, 0, (x & ~0xFFFFu) | v);
}

enum { R_XWA = 0, R_XBC = 1, R_XDE = 2, R_XHL = 3 };

/** @brief The interrupt numbers of VECT_INTLVSET (inferred: the order of the user vectors from the RTC alarm on). */
static const ngp_int_id intlv_sources[7] = {NGP_INT0, NGP_INT4, NGP_INT5, NGP_INTT0, NGP_INTT1, NGP_INTT2, NGP_INTT3};

static uint8_t inte_addr(ngp_int_id id, bool *high, ngp_int_id *partner)
{
    static const struct {
        ngp_int_id lo, hi;
    } pairs[11] = {
        {NGP_INT0, NGP_INTAD},     {NGP_INT4, NGP_INT5},       {NGP_INT6, NGP_INT7},       {NGP_INTT0, NGP_INTT1},
        {NGP_INTT2, NGP_INTT3},    {NGP_INTTR4, NGP_INTTR5},   {NGP_INTTR6, NGP_INTTR7},   {NGP_INTRX0, NGP_INTTX0},
        {NGP_INTRX1, NGP_INTTX1},  {NGP_INTTC0, NGP_INTTC1},   {NGP_INTTC2, NGP_INTTC3},
    };
    for (uint8_t i = 0; i < 11; i++) {
        if (pairs[i].lo == id || pairs[i].hi == id) {
            *high = pairs[i].hi == id;
            *partner = *high ? pairs[i].lo : pairs[i].hi;
            return (uint8_t)(0x70u + i);
        }
    }
    *high = false;
    *partner = id;
    return 0;
}

static void set_level(rl_ngp *h, ngp_int_id id, uint8_t level)
{
    bool high;
    ngp_int_id partner;
    uint8_t a = inte_addr(id, &high, &partner);
    const ngp_int *o = &h->m.ints[partner];
    uint8_t keep = (uint8_t)((o->priority & 7u) | (o->pending ? 8u : 0));
    uint8_t mine = (uint8_t)((level & 7u) | (h->m.ints[id].pending ? 8u : 0));
    io_write(h, a, high ? (uint8_t)(keep | mine << 4) : (uint8_t)(mine | keep << 4));
}

static bool flash_chip(rl_ngp *h, unsigned chip, ngp_flash **f)
{
    if (chip > 1 || !h->m.flash[chip].rom)
        return false;
    *f = &h->m.flash[chip];
    return true;
}

static void call_flashwrite(rl_ngp *h, rl_ctx *c)
{
    ngp_flash *f;
    uint32_t count = (rl_tlcs900h_bank(c, 3, R_XBC) & 0xFFFFu) * 256u;
    uint32_t src = rl_tlcs900h_bank(c, 3, R_XHL) & 0xFFFFFFu;
    uint32_t dst = rl_tlcs900h_bank(c, 3, R_XDE) & 0x1FFFFFu;
    if (!flash_chip(h, reg8(c, R_XWA, 0), &f) || dst + count > f->size) {
        set_ra3(c, RL_NGP_SYS_FAILURE);
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint8_t want = h->mem[(src + i) & 0xFFFFFFu];
        if (!ngp_flash_program(f, dst + i, want) || f->rom[dst + i] != want) {
            set_ra3(c, RL_NGP_SYS_FAILURE);
            return;
        }
    }
    set_ra3(c, RL_NGP_SYS_SUCCESS);
}

static void call_sysfontset(rl_ngp *h, rl_ctx *c)
{
    uint8_t arg = reg8(c, R_XWA, 0);
    unsigned bg = (arg >> 4) & 3u, fg = arg & 3u;
    for (unsigned ch = 0; ch < 256; ch++)
        for (unsigned y = 0; y < 8; y++) {
            unsigned bits = rl_ngp_sysfont[ch][y], word = 0;
            for (unsigned x = 0; x < 8; x++)
                word |= ((bits >> (7 - x)) & 1u ? fg : bg) << (14 - 2 * x);
            uint32_t at = 0xA000u + 16u * ch + 2u * y;
            kge_write(h, at, (uint8_t)word);
            kge_write(h, at + 1u, (uint8_t)(word >> 8));
        }
}

static void call_flashers(rl_ngp *h, rl_ctx *c, bool all)
{
    ngp_flash *f;
    if (!flash_chip(h, reg8(c, R_XWA, 0), &f)) {
        set_ra3(c, RL_NGP_SYS_FAILURE);
        return;
    }
    bool ok = true;
    if (all) {
        for (unsigned b = 0; b + 1u < f->count; b++)
            ok &= ngp_flash_erase(f, b) || !f->blocks[b].writable;
    } else {
        ok = ngp_flash_erase(f, reg8(c, R_XBC, 1));
    }
    set_ra3(c, ok ? RL_NGP_SYS_SUCCESS : RL_NGP_SYS_FAILURE);
}

static void call_flashprotect(rl_ngp *h, rl_ctx *c)
{
    ngp_flash *f;
    if (!flash_chip(h, reg8(c, R_XWA, 0), &f)) {
        set_ra3(c, RL_NGP_SYS_FAILURE);
        return;
    }
    unsigned first = reg8(c, R_XBC, 1), n = reg8(c, R_XBC, 0) ? reg8(c, R_XBC, 0) : 1u;
    bool ok = true;
    for (unsigned b = first; b < first + n; b++)
        ok &= ngp_flash_protect(f, b);
    set_ra3(c, ok ? RL_NGP_SYS_SUCCESS : RL_NGP_SYS_FAILURE);
}

static void call_rtcget(rl_ngp *h, rl_ctx *c)
{
    uint32_t dst = rl_tlcs900h_bank(c, 3, R_XHL) & 0xFFFFFFu;
    ngp_catch_up(&h->m, now_of(h));
    const ngp_rtc *r = &h->m.rtc;
    uint8_t v[7] = {r->year, r->month, r->day, r->hour, r->minute, r->second,
                    (uint8_t)((r->weekday & 15u) | (r->year & 3u) << 4)};
    for (unsigned i = 0; i < 7; i++)
        ngp_bus_write(&h->m, dst + i, v[i], now_of(h), true);
}

void rl_ngp_syscall(rl_ngp *h, rl_ctx *c, unsigned n)
{
    rl_ngp_bios *b = &h->bios;
    if (n < RL_NGP_SYSCALLS)
        b->calls[n]++;
    b->last = (uint8_t)n;
    c->time.budget -= CALL_CLOCKS;
    switch (n) {
    case RL_NGP_VECT_SHUTDOWN:
        b->shutdown = true;
        h->stop = true;
        rl_sched_break(h->cpu);
        break;
    case RL_NGP_VECT_CLOCKGEARSET:
        io_write(h, 0x80, (uint8_t)(reg8(c, R_XBC, 1) > 4 ? 4 : reg8(c, R_XBC, 1)));
        break;
    case RL_NGP_VECT_RTCGET:
        call_rtcget(h, c);
        break;
    case RL_NGP_VECT_INTLVSET:
        if (reg8(c, R_XBC, 0) < 7)
            set_level(h, intlv_sources[reg8(c, R_XBC, 0)], reg8(c, R_XBC, 1));
        break;
    case RL_NGP_VECT_SYSFONTSET:
        call_sysfontset(h, c);
        break;
    case RL_NGP_VECT_FLASHWRITE:
        call_flashwrite(h, c);
        break;
    case RL_NGP_VECT_FLASHALLERS:
        call_flashers(h, c, true);
        break;
    case RL_NGP_VECT_FLASHERS:
        call_flashers(h, c, false);
        break;
    case RL_NGP_VECT_ALARMSET:
    case RL_NGP_VECT_ALARMDOWNSET: {
        bool down = n == RL_NGP_VECT_ALARMDOWNSET;
        uint8_t *a = down ? b->alarm_down : b->alarm;
        a[0] = reg8(c, R_XDE, 1);
        a[1] = reg8(c, R_XBC, 1);
        a[2] = reg8(c, R_XBC, 0);
        if (down)
            b->alarm_down_on = true;
        else
            b->alarm_on = true;
        set_ra3(c, RL_NGP_SYS_SUCCESS);
        break;
    }
    case RL_NGP_VECT_FLASHPROTECT:
        call_flashprotect(h, c);
        break;
    case RL_NGP_VECT_GEMODESET:
        if (h->m.color)
            kge_write(h, 0x87E2, reg8(c, R_XBC, 1) ? 0x80 : 0x00);
        break;
    case RL_NGP_VECT_COMSENDSTATUS:
    case RL_NGP_VECT_COMRECIVESTATUS:
        set_rwa3(c, 0);
        break;
    case RL_NGP_VECT_COMGETDATA:
    case RL_NGP_VECT_COMGETBUFDATA:
        set_ra3(c, RL_NGP_SYS_FAILURE);
        break;
    default:
        set_ra3(c, RL_NGP_SYS_SUCCESS);
        break;
    }
}

static uint32_t pop(rl_ngp *h, rl_ctx *c, unsigned size)
{
    uint32_t v = rl_tlcs900h_read(c, h->mem, c->xsp, size);
    c->xsp += size;
    return v;
}

static void reti(rl_ngp *h, rl_ctx *c)
{
    uint16_t sr = (uint16_t)pop(h, c, 2);
    (void)pop(h, c, 4);
    c->intnest--;
    c->f = (uint8_t)sr;
    rl_tlcs900h_set_rfp(c, (sr >> 8) & 3u);
    rl_tlcs900h_iff(c, (uint8_t)((sr >> 12) & 7u));
}

static void leave(rl_ctx *c) { rl_tlcs900h_invalidate(c, &c->time.budget, 1u); }

#define SYSCALL_FN(n)                                                                                                   \
    static uint64_t syscall_##n(rl_ctx *c, uint8_t *mem)                                                               \
    {                                                                                                                  \
        (void)mem;                                                                                                     \
        rl_ngp *h = rl_ngp_of(c);                                                                                      \
        rl_ngp_syscall(h, c, n);                                                                                       \
        (void)pop(h, c, 4);                                                                                            \
        leave(c);                                                                                                      \
        return RL_OK;                                                                                                  \
    }

SYSCALL_FN(0)
SYSCALL_FN(1)
SYSCALL_FN(2)
SYSCALL_FN(3)
SYSCALL_FN(4)
SYSCALL_FN(5)
SYSCALL_FN(6)
SYSCALL_FN(7)
SYSCALL_FN(8)
SYSCALL_FN(9)
SYSCALL_FN(10)
SYSCALL_FN(11)
SYSCALL_FN(12)
SYSCALL_FN(13)
SYSCALL_FN(14)
SYSCALL_FN(15)
SYSCALL_FN(16)
SYSCALL_FN(17)
SYSCALL_FN(18)
SYSCALL_FN(19)
SYSCALL_FN(20)
SYSCALL_FN(21)
SYSCALL_FN(22)
SYSCALL_FN(23)
SYSCALL_FN(24)
SYSCALL_FN(25)
SYSCALL_FN(26)

static const rl_fn syscalls[RL_NGP_SYSCALLS] = {
    syscall_0,  syscall_1,  syscall_2,  syscall_3,  syscall_4,  syscall_5,  syscall_6,  syscall_7,  syscall_8,
    syscall_9,  syscall_10, syscall_11, syscall_12, syscall_13, syscall_14, syscall_15, syscall_16, syscall_17,
    syscall_18, syscall_19, syscall_20, syscall_21, syscall_22, syscall_23, syscall_24, syscall_25, syscall_26,
};

/** @brief The user vector in work RAM that interrupt vector 4k goes to, or 0 for one the BIOS keeps. */
static uint32_t user_slot(unsigned k)
{
    switch (k) {
    case 0x03: return 0x6FB8;
    case 0x04: return 0x6FBC;
    case 0x05: return 0x6FC0;
    case 0x06: return 0x6FC4;
    case 0x0A: return 0x6FC8;
    case 0x0B: return 0x6FCC;
    case 0x0C: return 0x6FD0;
    case 0x10: return 0x6FD4;
    case 0x11: return 0x6FD8;
    case 0x12: return 0x6FDC;
    case 0x13: return 0x6FE0;
    case 0x18: return 0x6FE4;
    case 0x19: return 0x6FE8;
    case 0x1D: return 0x6FF0;
    case 0x1E: return 0x6FF4;
    case 0x1F: return 0x6FF8;
    case 0x20: return 0x6FFC;
    default: return 0;
    }
}

static uint64_t forward(rl_ctx *c, uint8_t *mem, unsigned k)
{
    (void)mem;
    rl_ngp *h = rl_ngp_of(c);
    c->time.budget -= CALL_CLOCKS;
    leave(c);
    if (k == 0x01) {
        rl_ngp_syscall(h, c, reg8(c, R_XWA, 1));
        reti(h, c);
        return RL_OK;
    }
    if (k == 0x08) {
        uint32_t v = h->m.mem[RL_NGP_USER_SHUTDOWN] | 0x80u;
        h->m.mem[RL_NGP_USER_SHUTDOWN] = (uint8_t)v;
        reti(h, c);
        return RL_OK;
    }
    if (k == 0x09)
        return (uint64_t)rl_guest_fatal(c, "ngp", "the watchdog expired: the game did not write 0x4E to I/O 0x6F in time");
    if (k == 0x0B) {
        h->m.mem[RL_NGP_SYS_LEVER] = ngp_io_read(&h->m, 0xB0, now_of(h));
        io_write(h, 0x6F, 0x4E);
    }
    uint32_t slot = user_slot(k);
    uint32_t target = slot ? ld32(h->m.mem, slot) & 0xFFFFFFu : 0;
    if (!target || target == RL_NGP_VECTOR(0x3F)) {
        h->bios.unset++;
        reti(h, c);
        return RL_OK;
    }
    h->bios.forwarded++;
    return rl_indirect(c, target)(c, h->mem);
}

#define VECTOR_FN(k)                                                                                                    \
    static uint64_t vector_##k(rl_ctx *c, uint8_t *mem) { return forward(c, mem, k); }

VECTOR_FN(0x01)
VECTOR_FN(0x03)
VECTOR_FN(0x04)
VECTOR_FN(0x05)
VECTOR_FN(0x06)
VECTOR_FN(0x08)
VECTOR_FN(0x09)
VECTOR_FN(0x0A)
VECTOR_FN(0x0B)
VECTOR_FN(0x0C)
VECTOR_FN(0x10)
VECTOR_FN(0x11)
VECTOR_FN(0x12)
VECTOR_FN(0x13)
VECTOR_FN(0x18)
VECTOR_FN(0x19)
VECTOR_FN(0x1D)
VECTOR_FN(0x1E)
VECTOR_FN(0x1F)
VECTOR_FN(0x20)

static uint64_t vector_dummy(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_ngp *h = rl_ngp_of(c);
    h->bios.unset++;
    reti(h, c);
    leave(c);
    return RL_OK;
}

static uint64_t vector_other(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return (uint64_t)rl_guest_fatal(c, "ngp", "an interrupt the BIOS does not take (no user vector) was entered");
}

static const struct {
    uint8_t k;
    rl_fn fn;
} vectors[] = {
    {0x01, vector_0x01}, {0x03, vector_0x03}, {0x04, vector_0x04}, {0x05, vector_0x05}, {0x06, vector_0x06},
    {0x08, vector_0x08}, {0x09, vector_0x09}, {0x0A, vector_0x0A}, {0x0B, vector_0x0B}, {0x0C, vector_0x0C},
    {0x10, vector_0x10}, {0x11, vector_0x11}, {0x12, vector_0x12}, {0x13, vector_0x13}, {0x18, vector_0x18},
    {0x19, vector_0x19}, {0x1D, vector_0x1D}, {0x1E, vector_0x1E}, {0x1F, vector_0x1F}, {0x20, vector_0x20},
};

int rl_ngp_bios_install(rl_ngp *h)
{
    for (unsigned n = 0; n < RL_NGP_SYSCALLS; n++) {
        st32(h->mem, RL_NGP_SYSCALL_TABLE + 4u * n, RL_NGP_SYSCALL(n));
        if (rl_dispatch_set(RL_NGP_SYSCALL(n), syscalls[n]) != 0)
            return -1;
    }
    for (unsigned k = 0; k < 0x40; k++) {
        bool kept = false;
        for (size_t i = 0; i < sizeof vectors / sizeof vectors[0]; i++)
            kept |= vectors[i].k == k;
        st32(h->mem, RL_NGP_VECTOR_TABLE + 4u * k, kept ? RL_NGP_VECTOR(k) : RL_NGP_VECTOR(0x3E));
    }
    for (size_t i = 0; i < sizeof vectors / sizeof vectors[0]; i++)
        if (rl_dispatch_set(RL_NGP_VECTOR(vectors[i].k), vectors[i].fn) != 0)
            return -1;
    if (rl_dispatch_set(RL_NGP_VECTOR(0x3E), vector_other) != 0 || rl_dispatch_set(RL_NGP_VECTOR(0x3F), vector_dummy) != 0)
        return -1;
    return 0;
}

void rl_ngp_bios_boot(rl_ngp *h, uint8_t language)
{
    rl_ctx *c = h->ctx;
    uint8_t *mem = h->mem;
    bool color_cart = mem[NGP_CART0_BASE + 0x23] == 0x10;
    for (uint32_t a = RL_NGP_USER_VECTORS; a < 0x7000u; a += 4)
        st32(mem, a, RL_NGP_VECTOR(0x3F));
    mem[RL_NGP_BATTERY] = 0xFF;
    mem[RL_NGP_BATTERY + 1u] = 0x03;
    mem[RL_NGP_SYS_LEVER] = 0;
    mem[RL_NGP_USER_BOOT] = 0x40;
    mem[RL_NGP_USER_SHUTDOWN] = 0;
    mem[RL_NGP_USER_ANSWER] = 0;
    mem[RL_NGP_LANGUAGE] = language;
    mem[RL_NGP_OS_VERSION] = h->m.color ? 0x10 : 0x00;
    io_write(h, 0x80, 0);
    io_write(h, 0x6F, 0x4E);
    io_write(h, 0x38, 0x30);
    io_write(h, 0x71, 0x04);
    io_write(h, 0xB3, 0x04);
    kge_write(h, 0x8000, 0xC0);
    kge_write(h, 0x8002, 0);
    kge_write(h, 0x8003, 0);
    kge_write(h, 0x8004, NGP_KGE_WIDTH);
    kge_write(h, 0x8005, NGP_KGE_HEIGHT);
    if (h->m.color) {
        kge_write(h, 0x87E2, color_cart ? 0x00 : 0x80);
        if (!color_cart) {
            for (unsigned p = 0; p < 0x40; p++) {
                uint16_t v = (uint16_t)(0x0FFFu - (p & 7u) * 0x0222u);
                kge_write(h, 0x8380u + 2u * p, (uint8_t)v);
                kge_write(h, 0x8381u + 2u * p, (uint8_t)(v >> 8));
            }
        }
    }
    c->xsp = 0x6C00;
    c->iff = 7;
    c->rfp = 0;
    c->intnest = 0;
    rl_tlcs900h_update(c);
}
