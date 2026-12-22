/** @file wii_ax.h
 * @brief Wii AX task contracts. Independently implemented from documented wire behavior.
 */
#ifndef RELIFT_WII_AX_H
#define RELIFT_WII_AX_H
#include "gc.h"

#define RL_WII_AX_MAIL_CAPACITY 512u
#define RL_WII_AX_YIELD_DELAY 209u /* TB ticks. */
/* Existing implementation bounds, not claims about a hardware voice limit. */
#define RL_WII_AX_MAX_VOICES 128u
#define RL_WII_AX_PB_WORDS 155u

/* Canonical bus order: main L/R/S; AUX A/B/C L/R/S; remote 0/main,0/aux,
 * 1/main,1/aux,2/main,2/aux,3/main,3/aux. Regular buses have 96 samples,
 * remote buses use only their first 18 samples. All values are signed
 * 32-bit accumulators; additions wrap, final PCM output saturates. */
typedef struct rl_wii_ax {
    int32_t bus[20][96];
    /* Pending DSP-to-CPU mail after the current MMIO front word. Keep task
     * replies from later lists instead of overwriting an unread front. */
    uint32_t mail[RL_WII_AX_MAIL_CAPACITY];
    unsigned mail_head, mail_count;
    /* Delayed YIELD IRQs survive early reads. Index by the low eight bits
     * of the deadline; all outstanding ticks fit within one wheel turn. */
    uint64_t yield_irqs[4];
    uint16_t main_volume, aux_volume[3], release;
    unsigned syncs;
    bool initialized;
    bool resume_waiting_for_slot;
} rl_wii_ax;

/* Protocol owns hash variants and list bounds. No unknown-image fallback to
 * the Wii protocol. Old opcodes are normalized to modern numbering before
 * the command call; output always receives volume + two address pairs.
 * Check capacity for all replies before dispatching any command. */
bool rl_wii_ax_known(uint32_t hash);
bool rl_wii_ax_list(rl_gc *m, rl_wii_ax *ax, uint32_t address, unsigned words);

/* Mix owns modern opcodes 0..3, 5..13; END and PROCESS belong to protocol.
 * Reject unknown/truncated commands. Output increments ax->syncs, leaving
 * mailbox scheduling to the protocol integration. State lazily starts with
 * all last volumes at 0x8000; DSP reset clears the complete struct. */
bool rl_wii_ax_command(rl_gc *m, rl_wii_ax *ax, unsigned op, const uint16_t *args, unsigned words);

/* Voice owns PB layouts for all known hash variants, bounded linked-list
 * traversal, PCM/ADPCM source reads from Wii MEM1/MEM2, SRC/envelope/filters,
 * all regular and remote sends and PB writebacks. Unsupported inputs fail,
 * never silently disappear. All addresses are guest byte addresses except
 * the explicitly nibble/sample-unit source cursor fields. */
bool rl_wii_ax_voices(rl_gc *m, rl_wii_ax *ax, uint32_t address);
bool rl_wii_ax_load_coef(rl_gc *m, const char *path);
void rl_wii_ax_load_disc_coef(rl_gc *m, const char *disc);
#endif
