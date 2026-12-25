/**
 * @file gcr1541.c
 * @brief Commodore 64H156 gate array, a C port of MAME's c64h156
 * (BSD-3-Clause, see NOTICE). See gcr1541.h.
 */
#include "gcr1541.h"

#include <string.h>

#define FLUX_RNG_SEED 0x1234abcdu
#define CYCLES_TIME_DOMAIN_FILTER 40
#define NEXT_EVENT_HORIZON 16000u
#define NEVER UINT64_MAX

#define BIT(v, n) (((v) >> (n)) & 1)

const rl_floppy_drive_type rl_gcr1541_drive_type = {RL_FLOPPY_FORM_5_25, 84, 1, 300, 0, RL_FLOPPY_RATE_250, 5, 15000000};

static uint64_t ns_of(uint64_t tick)
{
    return (tick >> 1) * 125u + (tick & 1u) * 62u;
}

static uint32_t next_rand(rl_gcr1541 *g)
{
    if (!g->xorshift) {
        g->xorshift = FLUX_RNG_SEED;
    }
    g->xorshift ^= g->xorshift << 13;
    g->xorshift ^= g->xorshift >> 17;
    g->xorshift ^= g->xorshift << 5;
    return g->xorshift;
}

static void get_next_edge(rl_gcr1541 *g, uint64_t tick)
{
    if (g->disabled) {
        return;
    }
    uint64_t ns = ns_of(tick);
    g->edge = rl_floppy_next_transition(g->drive, ns ? ns - 1 : 0);
}

static void refresh_edge(rl_gcr1541 *g)
{
    if (g->oe && g->running) {
        get_next_edge(g, g->tm);
    }
}

static void start_writing(rl_gcr1541 *g, uint64_t tick)
{
    if (!g->dry) {
        rl_floppy_write_start(g->drive, ns_of(tick));
    }
}

static void stop_writing(rl_gcr1541 *g, uint64_t tick)
{
    if (!g->dry) {
        rl_floppy_write_end(g->drive, ns_of(tick));
    }
}

static void write_next_bit(rl_gcr1541 *g, bool bit)
{
    if (g->dry || !bit) {
        return;
    }
    uint64_t at = g->tm ? g->tm - 1 : 0;
    if (!rl_floppy_wpt_r(g->drive, ns_of(at))) {
        rl_floppy_write_flux(g->drive, ns_of(at));
    }
}

static void out_sync(rl_gcr1541 *g, uint64_t tick)
{
    if (g->pins.sync && !g->dry) {
        g->pins.sync(g->pins.user, tick, g->sync);
    }
}

static void out_byte(rl_gcr1541 *g, uint64_t tick)
{
    if (g->pins.byte && !g->dry) {
        g->pins.byte(g->pins.user, tick, g->byte);
    }
}

static void out_yb(rl_gcr1541 *g, uint64_t tick)
{
    if (g->pins.yb && !g->dry) {
        g->pins.yb(g->pins.user, tick, g->accl ? g->accl_yb : (uint8_t)g->shift_reg);
    }
}

static void live_start(rl_gcr1541 *g)
{
    g->running = true;
    g->shift_reg = 0;
    g->shift_reg_write = 0;
    g->cycle_counter = 0;
    g->cell_counter = 0;
    g->bit_counter = 0;
    g->zero_counter = 0;
    g->cycles_until_random_flux = (int)(next_rand(g) % 31) + 289;
    g->filter_counter = CYCLES_TIME_DOMAIN_FILTER;
    get_next_edge(g, g->tm);
}

static void live_abort(rl_gcr1541 *g)
{
    stop_writing(g, g->tm);
    g->running = false;
    bool sync_changed = !g->sync;
    bool byte_changed = !g->byte;
    g->sync = true;
    g->byte = true;
    g->byte_in = true;
    if (sync_changed) {
        out_sync(g, g->tm);
    }
    if (byte_changed) {
        out_byte(g, g->tm);
    }
}

static int next_bit(rl_gcr1541 *g)
{
    if (!g->oe) {
        return 0;
    }
    int bit = 0;
    if (g->filter_counter < CYCLES_TIME_DOMAIN_FILTER) {
        g->filter_counter++;
    }
    if (g->edge != NEVER) {
        uint64_t next = ns_of(g->tm + 1);
        if (g->edge < next) {
            if (g->filter_counter >= CYCLES_TIME_DOMAIN_FILTER) {
                bit = 1;
                g->filter_counter = 0;
                g->zero_counter = 0;
                g->cycles_until_random_flux = (int)(next_rand(g) % 31) + 289;
            }
            get_next_edge(g, g->tm + 1);
        }
    }
    if (!bit) {
        g->zero_counter++;
        if (g->zero_counter >= g->cycles_until_random_flux) {
            g->zero_counter = 0;
            g->cycles_until_random_flux = (int)(next_rand(g) % 367) + 33;
            bit = 1;
        }
    }
    return bit && g->oe;
}

static void skip_idle_cycles(rl_gcr1541 *g, uint64_t limit)
{
    int cycles = 15 - g->cycle_counter;
    if (g->oe) {
        int until = g->cycles_until_random_flux - g->zero_counter - 1;
        if (until < cycles) {
            cycles = until;
        }
    }
    if (cycles <= 0) {
        return;
    }
    uint64_t end = g->tm + (uint64_t)cycles;
    while (cycles > 0 && (end > limit || (g->oe && ns_of(end) > g->edge))) {
        cycles--;
        end--;
    }
    if (!cycles) {
        return;
    }
    g->tm = end;
    g->cycle_counter += cycles;
    if (g->oe) {
        g->zero_counter += cycles;
        g->filter_counter += cycles;
        if (g->filter_counter > CYCLES_TIME_DOMAIN_FILTER) {
            g->filter_counter = CYCLES_TIME_DOMAIN_FILTER;
        }
    }
}

static bool tick_once(rl_gcr1541 *g)
{
    bool syncpoint = false;
    bool was_sync = g->sync;
    bool was_byte = g->byte;
    int bit = next_bit(g);
    int cell_old = g->cell_counter;
    if (bit) {
        g->cycle_counter = g->ds;
        g->cell_counter = 0;
    } else {
        g->cycle_counter++;
        if (g->cycle_counter == 16) {
            g->cycle_counter = g->ds;
            g->cell_counter = (g->cell_counter + 1) & 0xf;
        }
        if (!BIT(cell_old, 1) && BIT(g->cell_counter, 1)) {
            g->shift_reg = (uint16_t)(((g->shift_reg << 1) | !(BIT(g->cell_counter, 3) || BIT(g->cell_counter, 2))) & 0x3ff);
            syncpoint = true;
        }
        if (BIT(cell_old, 1) && !BIT(g->cell_counter, 1) && !g->oe) {
            write_next_bit(g, BIT(g->shift_reg_write, 7));
        }
        bool sync = !(g->shift_reg == 0x3ff && g->oe);
        if (!sync) {
            g->bit_counter = 8;
        } else if (!BIT(cell_old, 1) && BIT(g->cell_counter, 1) && g->sync) {
            g->bit_counter = (g->bit_counter + 1) & 0xf;
        }
        bool byte = !(((g->bit_counter & 7) == 7) && g->soe && !(g->cell_counter & 2));
        bool load = !(((g->bit_counter & 7) == 7) && ((g->cell_counter & 3) == 3));
        if (!load) {
            g->shift_reg_write = g->oe ? (uint8_t)g->shift_reg : g->yb;
        } else if (!BIT(cell_old, 1) && BIT(g->cell_counter, 1)) {
            g->shift_reg_write = (uint8_t)(g->shift_reg_write << 1);
        }
        if (byte != g->byte && (!g->accl || (!byte && g->byte_in))) {
            g->byte = byte;
            syncpoint = true;
            if (!byte) {
                g->accl_yb = (uint8_t)g->shift_reg;
            }
        }
        g->byte_in = byte;
        if (sync != g->sync) {
            g->sync = sync;
            syncpoint = true;
        }
    }
    g->tm++;
    if (syncpoint) {
        out_yb(g, g->tm);
        if (g->sync != was_sync) {
            out_sync(g, g->tm);
            if (g->dry && g->hit == NEVER) {
                g->hit = g->tm;
            }
        }
        if (g->byte != was_byte) {
            out_byte(g, g->tm);
            if (g->dry && g->hit == NEVER) {
                g->hit = g->tm;
            }
        }
    }
    return !bit && !syncpoint;
}

void rl_gcr1541_run(rl_gcr1541 *g, uint64_t tick)
{
    if (!g->running) {
        if (tick > g->tm) {
            g->tm = tick;
        }
        return;
    }
    bool settled = false;
    for (;;) {
        if (g->dry && g->hit != NEVER) {
            return;
        }
        if (settled) {
            skip_idle_cycles(g, tick);
        }
        if (g->tm + 1 > tick) {
            return;
        }
        settled = tick_once(g);
    }
}

void rl_gcr1541_init(rl_gcr1541 *g, rl_floppy_drive *drive, const rl_gcr1541_pins *pins, uint64_t tick)
{
    memset(g, 0, sizeof *g);
    if (pins) {
        g->pins = *pins;
    }
    g->drive = drive;
    g->oe = true;
    g->hit = NEVER;
    g->edge = NEVER;
    g->sync = true;
    g->byte = true;
    g->byte_in = true;
    g->tm = tick;
    g->xorshift = FLUX_RNG_SEED;
}

void rl_gcr1541_reset(rl_gcr1541 *g, uint64_t tick)
{
    rl_gcr1541_run(g, tick);
    g->tm = tick > g->tm ? tick : g->tm;
    g->xorshift = FLUX_RNG_SEED;
    live_abort(g);
}

uint64_t rl_gcr1541_next_event(rl_gcr1541 *g, uint64_t tick)
{
    rl_gcr1541_run(g, tick);
    if (!g->running) {
        return NEVER;
    }
    rl_gcr1541 sim = *g;
    memset(&sim.pins, 0, sizeof sim.pins);
    sim.dry = true;
    sim.hit = NEVER;
    rl_gcr1541_run(&sim, g->tm + NEXT_EVENT_HORIZON);
    return sim.hit != NEVER ? sim.hit : g->tm + NEXT_EVENT_HORIZON;
}

void rl_gcr1541_media_changed(rl_gcr1541 *g, uint64_t tick)
{
    rl_gcr1541_run(g, tick);
    refresh_edge(g);
}

uint8_t rl_gcr1541_yb_r(rl_gcr1541 *g, uint64_t tick)
{
    rl_gcr1541_run(g, tick);
    return g->accl ? g->accl_yb : (uint8_t)g->shift_reg;
}

void rl_gcr1541_yb_w(rl_gcr1541 *g, uint64_t tick, uint8_t data)
{
    if (g->yb != data) {
        rl_gcr1541_run(g, tick);
        g->yb = data;
    }
}

void rl_gcr1541_test_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    (void)g;
    (void)tick;
    (void)state;
}

void rl_gcr1541_accl_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    if (g->accl != state) {
        rl_gcr1541_run(g, tick);
        g->accl = state;
    }
}

void rl_gcr1541_ted_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    if (g->ted != state) {
        rl_gcr1541_run(g, tick);
        if (g->ted && !state && g->accl && !g->byte) {
            g->byte = true;
            out_byte(g, g->tm);
        }
        g->ted = state;
    }
}

static void update_stepper(rl_gcr1541 *g, unsigned stp)
{
    int tracks = 0;
    uint64_t ns = ns_of(g->tm);
    switch (rl_floppy_cylinder(g->drive) & 3) {
    case 0:
        if (stp == 1) {
            tracks++;
        } else if (stp == 3) {
            tracks--;
        }
        break;
    case 1:
        if (stp == 2) {
            tracks++;
        } else if (stp == 0) {
            tracks--;
        }
        break;
    case 2:
        if (stp == 3) {
            tracks++;
        } else if (stp == 1) {
            tracks--;
        }
        break;
    default:
        if (stp == 0) {
            tracks++;
        } else if (stp == 2) {
            tracks--;
        }
        break;
    }
    if (tracks) {
        rl_floppy_dir_w(g->drive, ns, tracks > 0);
        rl_floppy_stp_w(g->drive, ns, true);
        rl_floppy_stp_w(g->drive, ns, false);
    }
}

void rl_gcr1541_mtr_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    if (g->mtr == state) {
        return;
    }
    rl_gcr1541_run(g, tick);
    g->mtr = state;
    rl_floppy_mon_w(g->drive, ns_of(g->tm), state);
    if (state) {
        if (!g->disabled && !g->running) {
            live_start(g);
        }
        update_stepper(g, g->stp);
        refresh_edge(g);
    } else {
        live_abort(g);
    }
}

void rl_gcr1541_disable_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    bool disabled = !state;
    if (g->disabled == disabled) {
        return;
    }
    rl_gcr1541_run(g, tick);
    if (disabled) {
        live_abort(g);
        g->disabled = true;
    } else {
        g->disabled = false;
        if (g->mtr && !g->running) {
            live_start(g);
        }
    }
}

void rl_gcr1541_oe_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    if (g->oe == state) {
        return;
    }
    rl_gcr1541_run(g, tick);
    g->oe = state;
    if (g->oe) {
        stop_writing(g, g->tm);
        refresh_edge(g);
    } else {
        start_writing(g, g->tm);
    }
}

void rl_gcr1541_soe_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    if (g->soe != state) {
        rl_gcr1541_run(g, tick);
        g->soe = state;
    }
}

void rl_gcr1541_atni_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    g->atni = state;
    if (g->pins.atn) {
        g->pins.atn(g->pins.user, tick, g->atni != g->atna);
    }
}

void rl_gcr1541_atna_w(rl_gcr1541 *g, uint64_t tick, bool state)
{
    g->atna = state;
    if (g->pins.atn) {
        g->pins.atn(g->pins.user, tick, g->atni != g->atna);
    }
}

void rl_gcr1541_stp_w(rl_gcr1541 *g, uint64_t tick, unsigned phase)
{
    g->stp = (uint8_t)(phase & 3);
    if (g->mtr) {
        rl_gcr1541_run(g, tick);
        update_stepper(g, g->stp);
        refresh_edge(g);
    }
}

void rl_gcr1541_ds_w(rl_gcr1541 *g, uint64_t tick, unsigned zone)
{
    uint8_t ds = (uint8_t)(zone & 3);
    if (g->ds != ds) {
        rl_gcr1541_run(g, tick);
        g->ds = ds;
    }
}

bool rl_gcr1541_sync_r(rl_gcr1541 *g, uint64_t tick)
{
    rl_gcr1541_run(g, tick);
    return g->sync;
}

bool rl_gcr1541_byte_r(rl_gcr1541 *g, uint64_t tick)
{
    rl_gcr1541_run(g, tick);
    return g->byte;
}

bool rl_gcr1541_atn_r(const rl_gcr1541 *g)
{
    return g->atni != g->atna;
}

bool rl_gcr1541_wps_r(rl_gcr1541 *g, uint64_t tick)
{
    return rl_floppy_wpt_r(g->drive, ns_of(tick));
}
