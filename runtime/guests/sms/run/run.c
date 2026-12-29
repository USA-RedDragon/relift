/**
 * @file run.c
 * @brief Lifted Master System and Game Gear code on the machine: the
 * entries of relift/sms/run.h, dispatch by the mapping, the instruction
 * boundary with its interrupts, and the run loop.
 *
 * Every instruction ends in rl_sms_sync, which advances the machine's clock
 * by the instruction's T-states and runs the boundary of the next one: the
 * NMI edge, then INT while IFF1 is set and the previous instruction was not
 * EI. An interrupt runs its lifted entry block (RL_Z80_ENTRY plus the kind)
 * in a host frame of its own.
 *
 * Host frames follow guest calls. A shadow stack holds the return address
 * of each open frame and the code the caller was lifted from (a ROM bank in
 * a slot, or a RAM group), so a return that goes elsewhere, or comes back
 * to a slot that now shows another bank, or to RAM that now holds other
 * bytes, unwinds to the run loop (RL_PEND_REDIRECT), which goes on at the
 * guest's pc through dispatch. Dispatch picks the function of the bank the
 * slot shows now, or of the RAM group whose opcode bytes the work RAM or
 * the cartridge RAM mapped there holds now. There
 * is no interpreter: the first instruction with no lifted body writes the
 * stop report and ends the run.
 */
#define RL_SMS_CART_STORAGE
#include "smsmain.h"

#include "core.h"
#include "z80.h"

#include <relift/frame.h>
#include <relift/pad.h>
#include <relift/settings.h>
#include <relift/sms/run.h>
#include <relift/z80/hook.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHADOW_MAX 256u
#define BANKS 256u
#define SLOT 0x4000u
/** @brief The lowest address code in RAM can have: cartridge RAM at 0x8000, work RAM at 0xC000. */
#define RAM_LO 0x8000u
/** @brief The ColecoVision's RAM: 1 KiB at 0x6000, mirrored to 0x7FFF. */
#define CV_RAM_LO 0x6000u
#define CV_RAM_HI 0x7FFFu
/** @brief The ColecoVision BIOS image's size at 0x0000. */
#define CV_BIOS 0x2000u
/** @brief code_bank's value for the ColecoVision BIOS. */
#define BANK_BIOS (-2)
/** @brief The MSX1 BIOS image's size in slot 0. */
#define MSX_BIOS 0x8000u
/** @brief An MSX cartridge unit: the 8 KiB a bank register switches. */
#define MSX_UNIT 0x2000u
/** @brief The most 8 KiB units of one MSX cartridge with lifted code (16 MiB, the sync info's 11 bits). */
#define MSX_UNITS 2047u

typedef struct ram_index {
    const rl_sms_ram_group *g;
    rl_fn *fns;
} ram_index;

typedef struct smsrun {
    sms m;
    rl_ctx *c;
    rl_fn *rom[BANKS][4];
    rl_fn *bios;
    rl_fn **cart[2];
    uint32_t cart_units[2];
    sms_msx_page view[4];
    uint32_t view_gen;
    bool view_ok;
    uint8_t m1;
    ram_index *ram;
    uint32_t ram_count;
    rl_fn *open;
    rl_fn entries[4];
    uint16_t shadow[SHADOW_MAX];
    uint32_t shadow_tag[SHADOW_MAX];
    uint32_t depth;
    uint16_t ret_to;
    bool done;
    uint16_t done_pc;
    bool stop;
    bool save_fresh;
    const char *save;
    rl_sms_frame_hook *hook;
    void *user;
    rl_sms_stats st;
    FILE *trace;
    uint64_t trace_left;
    FILE *ram_log;
    uint64_t ram_frame;
    uint64_t ram_edge;
} smsrun;

static smsrun G;

const rl_sms_stats *rl_sms_stats_get(void) { return &G.st; }

static sms_input_fn *g_input;
static void *g_input_user;

void rl_sms_input(sms_input_fn *fn, void *user)
{
    g_input = fn;
    g_input_user = user;
}

static sms_keys_fn *g_keys;
static void *g_keys_user;

void rl_sms_keys(sms_keys_fn *fn, void *user)
{
    g_keys = fn;
    g_keys_user = user;
}

static void keys_pull(void)
{
    if (!g_keys || G.m.system != SMS_SYSTEM_MSX1)
        return;
    uint8_t rows[SMS_PPI_ROWS] = {0};
    g_keys(g_keys_user, rows);
    sms_msx_keys(&G.m, rows);
}

static FILE *g_trace;
static uint64_t g_trace_count;
static FILE *g_ram_log;

void rl_sms_ram_log(FILE *f) { g_ram_log = f; }

void rl_sms_trace(FILE *f, uint64_t count)
{
    g_trace = f;
    g_trace_count = count;
}

static bool tracing(void)
{
    if (!G.trace_left)
        return false;
    G.trace_left--;
    return true;
}

static uint64_t now_in(const rl_ctx *c) { return G.m.cycles + (uint64_t)-c->time.budget; }

/* Code lookup. */

static bool is_cv(void) { return G.m.system == SMS_SYSTEM_CV; }

static bool is_msx(void) { return G.m.system == SMS_SYSTEM_MSX1; }

static bool korea8(void) { return G.m.mapper == SMS_MAPPER_KOREA_MSX || G.m.mapper == SMS_MAPPER_NEMESIS; }

/** @brief What page pc's page of the MSX1 shows now, resolved again after the machine bumps its view generation. */
static const sms_msx_page *msx_view(uint16_t pc)
{
    if (!G.view_ok || G.view_gen != G.m.msx.view_gen) {
        for (unsigned p = 0; p < 4; p++)
            sms_msx_page_view(&G.m, p, &G.view[p]);
        G.view_gen = G.m.msx.view_gen;
        G.view_ok = true;
    }
    return &G.view[pc >> 14];
}

/** @brief The 8 KiB unit the MSX1 shows at pc, -1 for open bus. */
static int32_t msx_unit(uint16_t pc) { return msx_view(pc)->unit[(pc >> 13) & 1u]; }

/** @brief The lowest address code in RAM can have on this console: any page can show RAM on the MSX1. */
static uint32_t ram_lo(void) { return is_msx() ? 0u : is_cv() ? CV_RAM_LO : RAM_LO; }

/** @brief Whether code in RAM can sit at a on this console, whatever the slots show. */
static bool ram_addr(uint32_t a) { return a >= ram_lo() && a <= 0xFFFFu && (!is_cv() || a <= CV_RAM_HI); }

/** @brief Whether RAM shows at pc now. */
static bool in_ram(uint16_t pc)
{
    if (is_msx())
        return msx_view(pc)->device == SMS_MSX_RAM;
    return ram_addr(pc);
}

/**
 * @brief Whether a fetch at pc reads the open bus, which the Master System II
 * and Game Gear pull up to 0xFF: the memory control port has unmapped the
 * cartridge (or the BIOS, or mapped the Game Gear BIOS window with no
 * BIOS) or work RAM there.
 */
static bool open_bus(uint16_t pc)
{
    const sms *m = &G.m;
    if (m->system == SMS_SYSTEM_MSX1)
        return msx_view(pc)->device == SMS_MSX_EMPTY || msx_unit(pc) < 0;
    if (m->system == SMS_SYSTEM_CV)
        return pc >= CV_BIOS && pc < CV_RAM_LO;
    if (m->system == SMS_SYSTEM_SG)
        return false;
    if (pc >= 0xC000)
        return !m->ram_enable && !(m->cart_enable && m->mapper == SMS_MAPPER_SEGA && m->ram_bank3);
    if (m->system == SMS_SYSTEM_GG || m->system == SMS_SYSTEM_GG_MS)
        return pc < 0x0400 && m->bios_enable;
    return m->mapper == SMS_MAPPER_BIOS ? !m->bios_enable : !m->cart_enable;
}

/** @brief The ROM bank the bytes at pc come from, BANK_BIOS for the ColecoVision BIOS, or -1 (RAM, cartridge RAM, the open bus or nothing). */
static int32_t code_bank(uint16_t pc)
{
    if (is_msx())
        return -1;
    if (is_cv()) {
        if (pc < CV_BIOS)
            return BANK_BIOS;
        return pc < 0x8000 ? -1 : sms_slot_bank(&G.m, pc >> 14);
    }
    if (pc >= 0xC000 || open_bus(pc))
        return -1;
    if (G.m.mapper == SMS_MAPPER_CODEMASTERS && G.m.cm_ram && pc >= 0xA000)
        return -1;
    if (pc < 0x0400 && G.m.mapper == SMS_MAPPER_SEGA && !sms_system_tms(G.m.system))
        return 0;
    return sms_slot_bank(&G.m, pc >> 14);
}

static bool ram_matches(const rl_sms_ram_group *g, uint16_t pc, uint32_t *at)
{
    uint32_t lo = 0, hi = g->count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (g->insns[mid].addr < pc)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == g->count || g->insns[lo].addr != pc)
        return false;
    const rl_sms_ram_insn *i = &g->insns[lo];
    for (uint32_t k = 0; k < i->len; k++)
        if ((i->check >> k & 1u) && sms_peek(&G.m, (uint16_t)(pc + k)) != i->bytes[k])
            return false;
    *at = lo;
    return true;
}

/** @brief The lifted function at pc of the MSX1 BIOS or cartridge shown there, NULL for none or RAM. */
static rl_fn msx_find(uint16_t pc)
{
    const sms_msx_page *v = msx_view(pc);
    int32_t u = v->unit[(pc >> 13) & 1u];
    if (v->device == SMS_MSX_BIOS)
        return G.bios && pc < MSX_BIOS ? G.bios[pc] : NULL;
    if (v->device != SMS_MSX_CART1 && v->device != SMS_MSX_CART2)
        return NULL;
    unsigned c = v->device - SMS_MSX_CART1;
    if (u < 0 || (uint32_t)u >= G.cart_units[c])
        return NULL;
    rl_fn *t = G.cart[c][(uint32_t)u * 8u + (pc >> 13)];
    return t ? t[pc & (MSX_UNIT - 1u)] : NULL;
}

static rl_fn find(uint16_t pc)
{
    if (open_bus(pc))
        return G.open ? G.open[pc] : NULL;
    if (is_msx() && !in_ram(pc))
        return msx_find(pc);
    if (korea8() && pc < 0xc000u) {
        int32_t page = sms_korea8_page(&G.m, pc);
        if (page < 0 || !G.cart[0] || (uint32_t)page >= G.cart_units[0])
            return NULL;
        rl_fn *t = G.cart[0][(uint32_t)page * 8u + (pc >> 13)];
        return t ? t[pc & (MSX_UNIT - 1u)] : NULL;
    }
    int32_t b = code_bank(pc);
    if (b == BANK_BIOS)
        return G.bios ? G.bios[pc] : NULL;
    if (b >= 0) {
        if ((uint32_t)b >= BANKS)
            return NULL;
        unsigned slot = pc < 0x0400 && G.m.mapper == SMS_MAPPER_SEGA ? 0 : pc >> 14;
        rl_fn *t = G.rom[b][slot];
        return t ? t[pc & (SLOT - 1u)] : NULL;
    }
    if (!in_ram(pc))
        return NULL;
    uint32_t lo = ram_lo();
    for (uint32_t k = 0; k < G.ram_count; k++) {
        uint32_t at;
        if (G.ram[k].fns[pc - lo] && ram_matches(G.ram[k].g, pc, &at))
            return G.ram[k].fns[pc - lo];
    }
    return NULL;
}

/** @brief Whether the code a block of unit tag (slot and bank or group plus one) assumes at pc is still there. */
static bool tag_ok(uint32_t tag, uint16_t pc)
{
    uint32_t unit = tag >> 2, slot = tag & 3u;
    if (!unit)
        return true;
    if (slot == RL_SMS_SLOT_RAM && unit == RL_SMS_UNIT_OPEN)
        return open_bus(pc);
    if (open_bus(pc))
        return false;
    if (slot == RL_SMS_SLOT_RAM) {
        uint32_t at;
        if (is_msx())
            return in_ram(pc) && unit - 1u < G.ram_count && ram_matches(G.ram[unit - 1u].g, pc, &at);
        return !in_ram(pc) || unit - 1u >= G.ram_count || ram_matches(G.ram[unit - 1u].g, pc, &at);
    }
    if (is_msx()) {
        const sms_msx_page *v = msx_view(pc);
        if (slot == RL_SMS_SLOT_CV_BIOS)
            return v->device == SMS_MSX_BIOS;
        return v->device == (sms_msx_device)(SMS_MSX_CART1 + slot) && msx_unit(pc) == (int32_t)(unit - 1u);
    }
    if (korea8())
        return pc < 0xc000u && slot == 0 && sms_korea8_page(&G.m, pc) == (int32_t)(unit - 1u);
    if (is_cv()) {
        if (slot == RL_SMS_SLOT_CV_BIOS)
            return true;
        if (pc < 0x8000 || (pc >> 14) - 2u != slot)
            return true;
        return code_bank(pc) == (int32_t)(unit - 1u);
    }
    if (pc >= 0xC000)
        return true;
    unsigned s = pc < 0x0400 && G.m.mapper == SMS_MAPPER_SEGA ? 0 : pc >> 14;
    if (s != slot)
        return true;
    return code_bank(pc) == (int32_t)(unit - 1u);
}

static uint32_t tag_of(uint32_t info) { return RL_SMS_SYNC_UNIT(info) << 2 | RL_SMS_SYNC_SLOT(info); }

/* Reports. */

static bool report_peek(uint64_t a, void *out, size_t n)
{
    if (a > 0xFFFF || n > 0x10000 - a)
        return false;
    uint8_t *o = out;
    for (size_t i = 0; i < n; i++)
        o[i] = sms_peek(&G.m, (uint16_t)(a + i));
    return true;
}

static void report_where(uint64_t a, char *buf, size_t n)
{
    if (is_msx() && a <= 0xFFFF) {
        const sms_msx_page *v = msx_view((uint16_t)a);
        int32_t u = v->unit[(a >> 13) & 1u];
        static const char *const dev[] = {"nothing", "the BIOS", "cartridge 1", "cartridge 2", "RAM"};
        snprintf(buf, n, "slot %u-%u (%s), 8 KiB unit %d, offset 0x%llx", v->primary, v->secondary,
                 dev[v->device <= SMS_MSX_RAM ? v->device : 0], u,
                 (unsigned long long)((uint64_t)(u < 0 ? 0 : u) * MSX_UNIT + (a & (MSX_UNIT - 1u))));
        return;
    }
    if (is_cv() && a <= 0xFFFF) {
        int32_t b = code_bank((uint16_t)a);
        if (a < CV_BIOS)
            snprintf(buf, n, "BIOS");
        else if (a < CV_RAM_LO)
            snprintf(buf, n, "open bus");
        else if (a < 0x8000)
            snprintf(buf, n, "RAM (1 KiB at 0x6000, mirrored)");
        else
            snprintf(buf, n, "cartridge bank %d (mapped now), file offset 0x%llx", b,
                     (unsigned long long)((uint64_t)b * SLOT + (a & (SLOT - 1u))));
        return;
    }
    if (a <= 0xFFFF && open_bus((uint16_t)a)) {
        snprintf(buf, n, "the open bus: the memory control port unmapped it");
        return;
    }
    if (a >= 0xC000) {
        snprintf(buf, n, "work RAM");
        return;
    }
    if (korea8()) {
        int32_t page = sms_korea8_page(&G.m, (uint16_t)a);
        snprintf(buf, n, "Korean 8 KiB page %d (mapped now)", page);
        return;
    }
    int32_t b = code_bank((uint16_t)a);
    if (b < 0)
        snprintf(buf, n, "cartridge RAM");
    else
        snprintf(buf, n, "ROM bank %d (mapped now), file offset 0x%llx", b,
                 (unsigned long long)((uint64_t)b * SLOT + (a & (SLOT - 1u))));
}

static const rl_report_guest g_report_guest = {report_peek, report_where, 0, NULL};

static int missed(rl_ctx *c, uint16_t pc)
{
    rl_miss_info mi = {pc, RL_SITE_NONE, RL_MISS_JUMP, 0};
    char where[96], what[256];
    report_where(pc, where, sizeof where);
    uint8_t b[4];
    report_peek(pc, b, 4);
    snprintf(what, sizeof what, "no lifted code at guest 0x%04x (%s), bytes %02x %02x %02x %02x", pc, where, b[0], b[1],
             b[2], b[3]);
    rl_report_stop(c, "missed code", what, &mi, NULL, 0);
    return rl_pend_exit_process(c, RL_EXIT_SOFTWARE);
}

static uint64_t miss_fn(rl_ctx *c, uint8_t *mem)
{
    G.st.dispatches++;
    rl_fn f = find(c->pc);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return (uint64_t)missed(c, c->pc);
}

/* The boundary. */

static int redirect(rl_ctx *c, uint16_t pc)
{
    G.st.redirects++;
    G.done = false;
    rl_pending *p = &rl_common(c)->pend;
    p->kind = RL_PEND_REDIRECT;
    p->pc = pc;
    p->sp = RL_SP_NONE;
    p->code = 0;
    return RL_PENDING;
}

static int enter_frame(uint16_t ret, uint32_t tag)
{
    if (G.depth >= SHADOW_MAX)
        return -1;
    G.shadow_tag[G.depth] = tag;
    G.shadow[G.depth++] = ret;
    return 0;
}

/** @brief The CPU T-state of the start of the frame edge line (240, or 192 on the SG-1000) of frame k. */
static uint64_t edge_cycle(uint64_t k)
{
    sms *m = &G.m;
    bool sg = sms_system_tms(m->system);
    uint64_t lines = sg ? sms_tms_lines(&m->tms) : sms_vdp_lines(&m->vdp);
    uint64_t line = sg ? 192u : 240u;
    return sms_cycle_of(m, (k * lines + line) * SMS_VDP_LINE);
}

static uint32_t ram_hash(void)
{
    const sms *m = &G.m;
    const uint8_t *ram = m->system == SMS_SYSTEM_MSX1 ? m->msx.ram : m->ram;
    size_t n = m->system == SMS_SYSTEM_MSX1 ? sizeof m->msx.ram : sms_system_tms(m->system) ? 0x400u : sizeof m->ram;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ ram[i]) * 16777619u;
    return h;
}

/** @brief Writes the work RAM hash of each frame at the first instruction boundary at or after its frame edge line, before interrupts are taken. */
static void ram_sample(void)
{
    while (G.m.cycles >= G.ram_edge) {
        fprintf(G.ram_log, "%llu\t%08x\n", (unsigned long long)G.ram_frame, ram_hash());
        G.ram_edge = edge_cycle(++G.ram_frame);
    }
}

/**
 * @brief Runs the boundary before the instruction at pc: takes the
 * interrupts that are due, each in a host frame that returns to pc in code
 * of tag. RL_OK when the instruction at pc may run.
 */
static int boundary(rl_ctx *c, uint8_t *mem, uint16_t pc, uint32_t tag)
{
    if (G.ram_log)
        ram_sample();
    for (;;) {
        if (G.stop)
            return rl_pend_exit_process(c, 0);
        sms *m = &G.m;
        if (m->cycles >= m->event_cycle)
            sms_catch_up(m, m->cycles);
        if (G.stop)
            return rl_pend_exit_process(c, 0);
        uint32_t kind;
        if (m->nmi) {
            m->nmi = false;
            /* coverage: sms/modes cpu.irq cpu.halt */
            kind = RL_Z80_ENTRY_NMI;
            G.st.nmis++;
        } else if (c->iff1 && !c->ei && sms_int_line(m, m->cycles)) {
            kind = c->im == 0 ? RL_Z80_ENTRY_IM0 : c->im == 1 ? RL_Z80_ENTRY_IM1 : RL_Z80_ENTRY_IM2;
            G.st.irqs++;
        } else {
            G.done = true;
            G.done_pc = pc;
            if (G.trace && tracing())
                fprintf(G.trace, "I\t%llu\t%04x\t%02x%02x\t%02x%02x\t%02x%02x\t%02x%02x\t%04x\t%04x\t%04x\t%02x\n",
                        (unsigned long long)m->cycles, pc, c->a, c->f, c->b, c->c, c->d, c->e, c->h, c->l, c->ix, c->iy,
                        c->sp, c->r);
            return RL_OK;
        }
        if (G.trace && G.trace_left)
            fprintf(G.trace, "Q\t%llu\t%s\t%04x\n", (unsigned long long)m->cycles, kind == RL_Z80_ENTRY_NMI ? "nmi" : "irq",
                    pc);
        G.done = false;
        if (enter_frame(pc, tag) != 0)
            return redirect(c, pc);
        c->ret = pc;
        c->pc = (uint16_t)(RL_Z80_ENTRY + kind);
        int r = (int)G.entries[kind](c, mem);
        if (r != RL_OK)
            return r;
        if (G.done && G.done_pc == pc)
            return RL_OK;
    }
}

static int returned(rl_ctx *c, uint8_t *mem, uint16_t pc)
{
    if (G.depth == 0) {
        G.ret_to = pc;
        return boundary(c, mem, pc, 0);
    }
    if (G.shadow[G.depth - 1] != pc)
        return redirect(c, pc);
    uint32_t tag = G.shadow_tag[--G.depth];
    if (!tag_ok(tag, pc))
        return redirect(c, pc);
    return boundary(c, mem, pc, tag);
}

int rl_sms_sync(rl_ctx *c, uint8_t *mem, uint64_t next, uint32_t info)
{
    if (next > 0xFFFFu)
        return RL_OK;
    G.m.cycles = now_in(c);
    c->time.budget = 0;
    G.st.insns++;
    uint16_t pc = (uint16_t)next;
    uint32_t tag = tag_of(info);
    switch (RL_SMS_SYNC_KIND(info)) {
    case RL_SMS_SYNC_RETURN:
        return returned(c, mem, pc);
    case RL_SMS_SYNC_CALL:
        G.st.calls++;
        if ((info & RL_SMS_SYNC_CHECK) && !tag_ok(tag, pc))
            return redirect(c, pc);
        if (enter_frame(RL_SMS_SYNC_RET(info), tag) != 0)
            return redirect(c, pc);
        break;
    default:
        if ((info & RL_SMS_SYNC_CHECK) && !tag_ok(tag, pc))
            return redirect(c, pc);
        break;
    }
    return boundary(c, mem, pc, (info & RL_SMS_SYNC_CHECK) ? tag : 0);
}

/* Bus. */

uint64_t rl_sms_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)mem;
    uint64_t now = now_in(c) + 3u, v = 0;
    for (uint32_t i = 0; i < size; i++)
        v |= (uint64_t)sms_read(&G.m, (uint16_t)(addr + i), now + 3u * i) << (8 * i);
    return v;
}

void rl_sms_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)mem;
    uint64_t now = now_in(c) + 3u;
    for (uint32_t i = 0; i < size; i++)
        sms_write(&G.m, (uint16_t)(addr + i), (uint8_t)(value >> (8 * i)), now + 3u * i);
}

uint8_t rl_sms_in(rl_ctx *c, uint16_t port)
{
    uint64_t t = now_in(c) + 4u;
    uint8_t v = sms_in(&G.m, port, t);
    if (G.trace && G.trace_left)
        fprintf(G.trace, "N\t%llu\t%02x\t%02x\n", (unsigned long long)t, port & 0xFFu, v);
    return v;
}

void rl_sms_out(rl_ctx *c, uint16_t port, uint8_t value)
{
    uint64_t t = now_in(c) + 4u;
    if (G.trace && G.trace_left)
        fprintf(G.trace, "O\t%llu\t%02x\t%02x\n", (unsigned long long)t, port & 0xFFu, value);
    sms_out(&G.m, port, value, t);
}

uint8_t rl_sms_halt(rl_ctx *c, uint8_t *mem, uint8_t iff1, uint8_t r)
{
    (void)mem;
    G.st.halts++;
    sms *m = &G.m;
    uint64_t now = now_in(c), k = 0, nop = 4u + G.m1;
    for (;;) {
        uint64_t t = now + nop * k;
        if (t >= m->event_cycle)
            sms_catch_up(m, t);
        bool irq = m->system == SMS_SYSTEM_CV ? false : sms_system_tms(m->system) ? m->tms.irq_level : m->vdp.irq_level;
        if (G.stop || m->nmi || (iff1 && irq))
            break;
        uint64_t e = m->event_cycle;
        k = e <= t ? k + 1 : (e - now + nop - 1u) / nop;
    }
    c->time.budget -= (int64_t)(nop * k);
    return (uint8_t)((r & 0x80u) | ((r + k) & 0x7Fu));
}

/* The hooks of bundled mods. */

static uint8_t hook_peek(rl_ctx *c, uint16_t a)
{
    (void)c;
    return sms_peek(&G.m, a);
}

static void hook_poke(rl_ctx *c, uint16_t a, uint8_t v)
{
    sms_write(&G.m, a, v, now_in(c));
}

/** @brief The return address a hook's call pushes: where the callee's RET lands, which the boundary there takes as the end of the call. */
#define HOOK_RET 0xFFFFu

/**
 * @brief Runs the guest function at fn from a hook: the clock of the open instruction is flushed to the machine, a
 * host frame returning to HOOK_RET is opened and the callee runs through dispatch until its RET lands there.
 */
static int hook_call(rl_ctx *c, uint8_t *mem, uint16_t fn)
{
    G.m.cycles = now_in(c);
    c->time.budget = 0;
    uint32_t depth = G.depth;
    bool done = G.done;
    uint16_t done_pc = G.done_pc;
    uint16_t ret_to = G.ret_to;
    c->sp = (uint16_t)(c->sp - 2u);
    sms_write(&G.m, c->sp, (uint8_t)HOOK_RET, G.m.cycles);
    sms_write(&G.m, (uint16_t)(c->sp + 1u), (uint8_t)(HOOK_RET >> 8), G.m.cycles);
    rl_fn f = find(fn);
    int r;
    if (!f) {
        r = missed(c, fn);
    } else if (enter_frame(HOOK_RET, 0) != 0) {
        r = rl_guest_fatal(c, "mods", "the hook call of 0x%04x is too deep", fn);
    } else {
        c->pc = fn;
        r = (int)f(c, mem);
        rl_pending *p = &rl_common(c)->pend;
        if (r != RL_OK && p->kind == RL_PEND_REDIRECT && p->pc == HOOK_RET) {
            p->kind = RL_PEND_NONE;
            p->sp = RL_SP_NONE;
            r = RL_OK;
        }
    }
    G.depth = depth;
    G.done = done;
    G.done_pc = done_pc;
    G.ret_to = ret_to;
    return r;
}

static const rl_z80_hook_ops g_hook_ops = {.peek = hook_peek, .poke = hook_poke, .call = hook_call};

/* The run. */


#ifndef RL_CARTRIDGE
static void publish_pad(uint32_t mask)
{
    static const struct { uint32_t bit, button; } map[] = {
        {SMS_BUTTON_UP, RL_PAD_UP}, {SMS_BUTTON_DOWN, RL_PAD_DOWN}, {SMS_BUTTON_LEFT, RL_PAD_LEFT},
        {SMS_BUTTON_RIGHT, RL_PAD_RIGHT}, {SMS_BUTTON_1, RL_PAD_A}, {SMS_BUTTON_2, RL_PAD_B},
        {SMS_BUTTON_START, RL_PAD_PLUS}, {SMS_BUTTON_RESET, RL_PAD_MINUS},
    };
    rl_pad_state pad = {.connected = true};
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (mask & map[i].bit)
            pad.buttons |= map[i].button;
    rl_pad_publish(0, &pad);
}
#endif

static void on_frame(void *user, uint64_t frame)
{
    (void)user;
    keys_pull();

#ifndef RL_CARTRIDGE
    rl_frame_presented();
    publish_pad(G.m.buttons);
#endif
    if (G.hook && G.hook(G.user, &G.m, frame))
        G.stop = true;
}

static int add_rom(const rl_sms_rom_unit *u)
{
    if (u->bank >= BANKS || u->slot > (is_cv() ? 3 : 2) || (is_cv() && u->slot < 2))
        return -1;
    rl_fn **t = &G.rom[u->bank][u->slot];
    if (!*t && !(*t = calloc(SLOT, sizeof(rl_fn))))
        return -1;
    uint32_t base = u->slot * SLOT;
    for (uint32_t i = 0; i < u->unit->fn_count; i++) {
        const rl_fn_entry *e = &u->unit->fns[i];
        uint64_t n = (e->flags & RL_FN_RANGE) ? e->guest_size : 1;
        for (uint64_t j = 0; j < n; j++) {
            uint64_t a = e->guest_addr + j;
            if (a >= base && a < base + SLOT && !(*t)[a - base])
                (*t)[a - base] = e->fn;
        }
    }
    return 0;
}

static int add_cart(const rl_sms_cart_unit *u)
{
    unsigned c = u->cart;
    if (c > 1 || u->half > 7 || u->bank >= MSX_UNITS ||
        (!is_msx() && (!korea8() || c != 0 || u->half >= 6)))
        return -1;
    if (!G.cart[c]) {
        G.cart[c] = calloc((size_t)MSX_UNITS * 8u, sizeof(rl_fn *));
        if (!G.cart[c])
            return -1;
        G.cart_units[c] = MSX_UNITS;
    }
    rl_fn **t = &G.cart[c][u->bank * 8u + u->half];
    if (!*t && !(*t = calloc(MSX_UNIT, sizeof(rl_fn))))
        return -1;
    uint32_t base = u->half * MSX_UNIT;
    for (uint32_t i = 0; i < u->unit->fn_count; i++) {
        const rl_fn_entry *e = &u->unit->fns[i];
        uint64_t n = (e->flags & RL_FN_RANGE) ? e->guest_size : 1;
        for (uint64_t j = 0; j < n; j++) {
            uint64_t a = e->guest_addr + j;
            if (a >= base && a < base + MSX_UNIT && !(*t)[a - base])
                (*t)[a - base] = e->fn;
        }
    }
    return 0;
}

static int add_bios(const rl_unit *u)
{
    const uint32_t size = is_msx() ? MSX_BIOS : CV_BIOS;
    G.bios = calloc(size, sizeof(rl_fn));
    if (!G.bios)
        return -1;
    for (uint32_t i = 0; i < u->fn_count; i++) {
        const rl_fn_entry *e = &u->fns[i];
        uint64_t n = (e->flags & RL_FN_RANGE) ? e->guest_size : 1;
        for (uint64_t j = 0; j < n && e->guest_addr + j < size; j++)
            if (!G.bios[e->guest_addr + j])
                G.bios[e->guest_addr + j] = e->fn;
    }
    return 0;
}

static int add_ram(ram_index *x, const rl_sms_ram_group *g)
{
    const uint32_t lo = ram_lo();
    x->g = g;
    x->fns = calloc(0x10000u - lo, sizeof(rl_fn));
    if (!x->fns)
        return -1;
    for (uint32_t i = 0; i < g->unit->fn_count; i++) {
        const rl_fn_entry *e = &g->unit->fns[i];
        uint64_t n = (e->flags & RL_FN_RANGE) ? e->guest_size : 1;
        for (uint64_t j = 0; j < n; j++) {
            uint64_t a = e->guest_addr + j;
            if (a >= lo && ram_addr((uint32_t)a) && !x->fns[a - lo])
                x->fns[a - lo] = e->fn;
        }
    }
    return 0;
}

static int add_open(const rl_unit *u)
{
    G.open = calloc(0x10000u, sizeof(rl_fn));
    if (!G.open)
        return -1;
    for (uint32_t i = 0; i < u->fn_count; i++) {
        const rl_fn_entry *e = &u->fns[i];
        uint64_t n = (e->flags & RL_FN_RANGE) ? e->guest_size : 1;
        for (uint64_t j = 0; j < n && e->guest_addr + j <= 0xFFFF; j++)
            if (!G.open[e->guest_addr + j])
                G.open[e->guest_addr + j] = e->fn;
    }
    return 0;
}

static void release(void)
{
    for (uint32_t b = 0; b < BANKS; b++)
        for (uint32_t s = 0; s < 4; s++)
            free(G.rom[b][s]);
    free(G.bios);
    for (unsigned c = 0; c < 2; c++) {
        for (uint32_t k = 0; G.cart[c] && k < G.cart_units[c] * 8u; k++)
            free(G.cart[c][k]);
        free(G.cart[c]);
    }
    for (uint32_t k = 0; k < G.ram_count; k++)
        free(G.ram[k].fns);
    free(G.ram);
    free(G.open);
    sms_free(&G.m);
}

/* The mapper defines the image capacity. No cartridge-header flag identifies
 * battery RAM; only a write to mapped cart RAM makes an image necessary. */
static size_t battery_size(const sms *m)
{
    bool msx_sram = m->system == SMS_SYSTEM_MSX1 &&
                    (m->mapper == SMS_MAPPER_ASCII8_SRAM || m->mapper == SMS_MAPPER_ASCII16_SRAM);
    if (sms_system_tms(m->system) ? !msx_sram : (m->mapper != SMS_MAPPER_SEGA && m->mapper != SMS_MAPPER_CODEMASTERS))
        return 0;
    return m->cart_ram_mask + 1u;
}

typedef enum battery_mount_result { BATTERY_MISSING, BATTERY_LOADED, BATTERY_REJECTED } battery_mount_result;

static battery_mount_result battery_mount(sms *m, const char *path, const size_t len)
{
    FILE *f = rl_file_save_open(path);
    if (!f)
        return errno == ENOENT ? BATTERY_MISSING : BATTERY_REJECTED;
    uint8_t image[sizeof m->cart_ram];
    bool ok = fread(image, 1, len, f) == len && fgetc(f) == EOF && !ferror(f);
    ok = fclose(f) == 0 && ok;
    if (ok)
        memcpy(m->cart_ram, image, len);
    return ok ? BATTERY_LOADED : BATTERY_REJECTED;
}

int rl_sms_run(const rl_sms_program *p, const uint32_t *inputs, size_t input_count, rl_sms_frame_hook *hook, void *user)
{
    return sms_run_saved(p, inputs, input_count, hook, user, NULL, NULL);
}

void sms_battery_flush(sms *m)
{
    const char *save = G.save;
    const size_t len = battery_size(m);
    if (!save || !len || !m->cart_ram_dirty)
        return;
    rl_file_save_result result = G.save_fresh ? rl_file_save_write_exclusive(save, m->cart_ram, len) :
        rl_file_save_write(save, m->cart_ram, len);
    if (!rl_file_save_complete(result)) {
        rl_log(RL_LOG_WARN, "sms", "could not write the save %s", save);
        return;
    }
    G.save_fresh = false;
    m->cart_ram_dirty = false;
}

int sms_run_saved(const rl_sms_program *p, const uint32_t *inputs, size_t input_count, rl_sms_frame_hook *hook,
                  void *user, const char *save, const char *legacy_save)
{
#ifdef RL_CARTRIDGE
    if (p->mods) {
        rl_log(RL_LOG_ERROR, "sms", "bundled mods are not supported in the static cartridge profile");
        return 1;
    }
#endif
    memset(&G, 0, sizeof G);
    G.hook = hook;
    G.user = user;
    G.trace = g_trace;
    G.trace_left = g_trace_count;
    G.ram_log = g_ram_log;
    sms_config cfg = {.system = p->system, .region = p->region, .mapper = p->mapper, .bios = p->bios,
                      .bios_len = p->bios_len, .genesis_slot = p->genesis_slot};
    if (p->system == SMS_SYSTEM_MS && !p->genesis_slot)
        cfg.vdp_revision = rl_setting_enum("sms.video_chip") == 1 ? 1 : 2;
    cfg.msx.no_m1_wait = p->system == SMS_SYSTEM_MSX1 && !p->m1_extra;
    G.m1 = p->system == SMS_SYSTEM_MSX1 ? p->m1_extra : 0;
    if (sms_init(&G.m, &cfg, p->rom, p->rom_len) != 0)
        return 1;
    G.m.inputs = inputs;
    G.m.input_count = input_count;
    G.m.input = g_input;
    G.m.input_user = g_input_user;
    G.m.buttons = input_count ? inputs[0] : g_input ? g_input(g_input_user) : 0;
    keys_pull();
#ifndef RL_CARTRIDGE
    publish_pad(G.m.buttons);
#endif
    G.m.on_frame = on_frame;
    G.ram_edge = edge_cycle(0);
    static rl_guest_desc guest = {.name = "sms", .page_size = 0x400, .address_bits = 18};
    guest.tick_hz = sms_cpu_hz_numerator(G.m.region);
    guest.tick_hz_denominator = sms_hz_denominator(G.m.region);
    if (rl_core_init(&guest, rl_z80_cpu()) != 0)
        return 1;
    rl_startup *tx = rl_startup_replace();
    const rl_unit *list[] = {p->entries};
    if (rl_startup_units(tx, list, 1) != 0) {
        fprintf(stderr, "relift-sms: the lifted units do not match this runtime\n");
        goto fail;
    }
    for (uint32_t k = 0; k < 4; k++) {
        G.entries[k] = rl_startup_find(tx, RL_Z80_ENTRY + k);
        if (!G.entries[k]) {
            fprintf(stderr, "relift-sms: interrupt entry %u is not lifted\n", k);
            goto fail;
        }
    }
    for (uint32_t k = 0; k < p->rom_count; k++)
        if (add_rom(&p->roms[k]) != 0)
            goto fail;
    G.ram = calloc(p->ram_count ? p->ram_count : 1, sizeof *G.ram);
    if (!G.ram)
        goto fail;
    G.ram_count = p->ram_count;
    for (uint32_t k = 0; k < p->ram_count; k++)
        if (add_ram(&G.ram[k], &p->rams[k]) != 0)
            goto fail;
    if (p->open && add_open(p->open) != 0)
        goto fail;
    if (p->bios_unit && add_bios(p->bios_unit) != 0)
        goto fail;
    for (uint32_t k = 0; (is_msx() || korea8()) && k < p->cart_count; k++)
        if (p->carts[k].unit && add_cart(&p->carts[k]) != 0)
            goto fail;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        goto fail;
    if (rl_startup_commit(tx) != 0) {
        rl_thread_free(t);
        tx = NULL;
        goto fail;
    }
    rl_z80_set_miss(miss_fn);
    rl_z80_set_hook_ops(&g_hook_ops);
#ifndef RL_CARTRIDGE
    rl_frame_reset();
    rl_mods_reset();
    if (rl_mods_attach(p->mods, NULL, NULL, NULL) != 0)
        return 1;
#endif
    rl_report_set_guest(&g_report_guest);
    rl_report_info("guest", "sms");
    rl_report_module("rom", 0, 0x10000, NULL);
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    G.c = c;
    c->sp = sms_system_tms(p->system) ? 0xFFFFu : 0xFFFDu;
    c->time.budget = 0;
    G.save = save;
    const size_t save_len = battery_size(&G.m);
    if (save && save_len) {
        battery_mount_result mount = battery_mount(&G.m, save, save_len);
        /* A Game Gear session starting without its own image must never clobber
         * one published during play, whether or not we could read a legacy save. */
        G.save_fresh = p->system == SMS_SYSTEM_GG && mount == BATTERY_MISSING;
        if (mount == BATTERY_REJECTED) {
            rl_log(RL_LOG_WARN, "sms", "could not load the save %s; leaving it untouched", save);
            G.save = NULL;
        } else if (G.save_fresh && legacy_save &&
                   battery_mount(&G.m, legacy_save, save_len) == BATTERY_LOADED) {
            /* A raw legacy file proves only product code and size, not which system wrote it. */
            rl_log(RL_LOG_INFO, "sms", "loaded legacy save %s read-only; new saves go to %s", legacy_save, save);
        }
    }
    uint16_t pc = 0;
    int r;
    for (;;) {
        G.depth = 0;
        r = G.done && G.done_pc == pc ? RL_OK : boundary(c, NULL, pc, 0);
        if (r == RL_OK) {
            rl_fn f = find(pc);
            if (!f) {
                r = missed(c, pc);
            } else {
                c->pc = pc;
                G.ret_to = pc;
                r = (int)f(c, NULL);
                if (r == RL_OK) {
                    pc = G.ret_to;
                    continue;
                }
            }
        }
        rl_pending *pend = &rl_common(c)->pend;
        if (r == RL_PENDING && pend->kind == RL_PEND_REDIRECT) {
            pc = (uint16_t)pend->pc;
            pend->kind = RL_PEND_NONE;
            pend->sp = RL_SP_NONE;
            continue;
        }
        break;
    }
    rl_pending *pend = &rl_common(c)->pend;
    int code = pend->kind == RL_PEND_EXIT_PROCESS ? (int)pend->code : 1;
    sms_battery_flush(&G.m);
    release();
    return G.stop ? 0 : code;

fail:
    rl_startup_abort(tx);
    release();
    memset(&G, 0, sizeof G);
    return 1;
}