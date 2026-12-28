/** @file machine.h
 * @brief The Genesis and optional expansion on one scheduler. Call after rl_core_init with the main 68000.
 */
#ifndef RELIFT_GENESIS_MACHINE_H
#define RELIFT_GENESIS_MACHINE_H

#include <relift/sched.h>
#include "bus.h"
#include "core.h"
#include "mdio.h"
#include "vdp.h"

typedef struct md_machine md_machine;

typedef struct md_machine_expansion {
    rl_md_expansion exp;
    void *opaque;
    void (*sched_config)(void *opaque, rl_sched_config *cfg, uint64_t *ticks_per_master);
    int (*attach)(void *opaque, rl_sched *s, rl_sched_cpu *main_cpu);
    int (*spawn)(void *opaque);
    void (*stop)(void *opaque);
    void (*frame_limit)(void *opaque);
    void (*bind)(void *opaque, md_machine *m);
    /** @brief Add expansion sound to the interleaved 48 kHz host frame. */
    void (*mix_audio)(void *opaque, uint64_t master, int16_t *samples, size_t frames);
} md_machine_expansion;

typedef struct md_machine_config {
    md_cart cart;
    bool pal, tmss, japan;
    bool model3_va2, no_ext_connector;
    uint32_t ram_seed;
    const md_machine_expansion *expansion;
    const rl_unit *const *main_units;
    const rl_unit *const *z80_units;
    uint32_t main_count, z80_count;
    const char *save_path;
    void *user;
    /** @brief Called once per frame. True requests a clean stop. Audio is interleaved stereo at 48000 Hz. */
    bool (*frame)(void *user, md_machine *m, const int16_t *audio, size_t frames);
    /** @brief Runtime report identity; NULL selects Genesis. */
    const char *guest_name;
    /** @brief Use the pending process exit status rather than RL_PENDING when Main stops. */
    bool pending_exit_status;
} md_machine_config;

struct md_machine {
    md_bus bus;
    md_io io;
    md_vdp vdp;
    rl_sched *sched;
    rl_sched_cpu *main_cpu, *z80_cpu;
    uint64_t ticks_per_master;
    uint64_t io_clock;
    bool port_irq;
    struct md_state *state;
};

int md_machine_init(md_machine *m, const md_machine_config *cfg);
int md_machine_run(md_machine *m);
const rl_ctx *md_machine_main_context(const md_machine *m);
void md_machine_reset_button(md_machine *m, bool pressed);
void md_machine_cart_vres(md_machine *m, bool asserted);
/** @brief Stop all CPUs from a scheduled guest fiber and return result from md_machine_run. */
void md_machine_finish(md_machine *m, int result);
uint64_t md_machine_master_of(const md_machine *m, uint64_t tick);
void md_machine_free(md_machine *m);
/** @brief Latch the expansion's independent level-two request until CPU acknowledge. */
void md_machine_irq2(md_machine *m);

#endif
