/**
 * @file wsrun.h
 * @brief The WonderSwan machine bound to the device scheduler and the V30MZ
 * layer: one device for the ports and the ROM windows' writes, one event at
 * the next display line, the interrupt controller as the CPU layer's
 * request, the bus speeds of HW_FLAGS in the context, banked dispatch of the
 * lifted units and the sync point of run.h.
 *
 * No boot ROM image is needed. Without one the machine starts at FFFF:0000
 * in the post-boot state (ws_boot_state). With a user-supplied one it is
 * mapped at the top of the address space from reset until the lockout bit
 * is set; its code needs a lifted boot unit (run.h, RL_WS_BOOT_UNIT_TODO).
 */
#ifndef RELIFT_WS_RUN_H
#define RELIFT_WS_RUN_H

#include <relift/sched.h>
#include <relift/v30mz/abi.h>

#include "core.h"
#include "include/relift/ws/run.h"
#include "v30mz.h"
#include "ws.h"
#include "wsprog.h"

/** @brief Counts of a run. */
typedef struct rl_ws_stats {
    uint64_t bank_dispatches;
    uint64_t iram_dispatches;
    uint64_t bank_redirects;
    uint64_t iram_redirects;
    uint64_t return_redirects;
    uint64_t irqs;
} rl_ws_stats;

struct rl_ws;
/** @brief Called at each frame edge. Return true to end the run. */
typedef bool rl_ws_frame_fn(struct rl_ws *h, uint64_t frame);

#define RL_WS_SHADOW_MAX 256u

/** @brief The running console. */
typedef struct rl_ws {
    ws m;
    uint8_t *mem;
    const rl_ws_code *code;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_ctx *ctx;
    rl_device dev;
    rl_event ev;
    rl_v30mz_ints ints;
    rl_ws_stats stats;
    uint32_t shadow[RL_WS_SHADOW_MAX];
    uint32_t depth;
    const rl_unit *bank_unit[256];
    bool stop;
    rl_ws_frame_fn *on_frame;
    void *user;
} rl_ws;

/** @brief The guest descriptor for rl_core_init with rl_v30mz_cpu(). */
const rl_guest_desc *rl_ws_guest(void);

/**
 * @brief Powers the console on: the machine, the scheduler with the CPU at
 * the machine's clock, the thread bound to it, the entry unit in the
 * dispatch table, the banked dispatch of code, and the start state: the
 * post-boot registers and ports without a boot ROM, or power-on with the
 * boot ROM mapped. Call after rl_core_init. Returns 0 or -1.
 */
int rl_ws_init(rl_ws *h, const ws_config *cfg, const rl_ws_code *code);
/** @brief Runs from FFFF:0000 until on_frame ends it or a stop. Returns rl_v30mz_run's result. */
int rl_ws_run(rl_ws *h);
/** @brief Frees the scheduler, the thread, the memory window and the SRAM. */
void rl_ws_free(rl_ws *h);
/** @brief The console of the context's thread, or NULL. */
rl_ws *rl_ws_of(rl_ctx *c);
/** @brief The lifted function at block key under the current mapping (bank unit, RAM group or entry), or NULL. */
rl_fn rl_ws_find(rl_ws *h, uint64_t key);

#endif
