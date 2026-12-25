/**
 * @file vbrun.h
 * @brief The program side of a lifted Virtual Boy cartridge: its units and
 * ROM, the miss path that stops with the stop report, and the headless main.
 */
#ifndef RELIFT_VBRUN_H
#define RELIFT_VBRUN_H

#include "vb.h"

/** @brief What the program file of a build gives the runtime. */
typedef struct rl_vb_program {
    /** @brief The title, for reports. */
    const char *title;
    /** @brief The ROM image. */
    const uint8_t *rom;
    size_t rom_len;
    /** @brief The lifted units: the entry blocks and the cartridge. */
    const rl_unit *const *units;
    uint32_t unit_count;
} rl_vb_program;

/** @brief Counts of the sync points' and the miss path's work. */
typedef struct rl_vb_stats {
    /** @brief Returns that did not go back to their call. */
    uint64_t return_redirects;
    /** @brief Dispatch misses (each one ends the run). */
    uint64_t misses;
} rl_vb_stats;

/** @brief The counts. */
RL_RUNTIME_API const rl_vb_stats *rl_vb_stats_get(void);
/** @brief Empties the shadow stack and the counts. */
RL_RUNTIME_API void rl_vb_shadow_reset(void);
/** @brief Makes a dispatch miss write the stop report and end the run. */
RL_RUNTIME_API void rl_vb_miss_install(void);
/**
 * @brief The main of a build: `--headless --frames N` runs N frames and
 * prints "frames N timer T vip V misses M wram w0 w1 w2 w3 w4 hash H audio
 * A S": the timer and VIP interrupts entered, the dispatch misses, the first
 * five words of work RAM and the FNV-1a hash of all of it, and the stereo
 * frames the sound unit made by the last frame start with the FNV-1a hash of
 * their samples. The frames go to the runtime's audio output unless
 * `--no-audio`; RELIFT_VB_VSU_RAW names a file that gets each frame's channel
 * sums (left and right, 16-bit little-endian, before the mixer keeps their top
 * 10 bits) for check/oracle/mednafen/vsu-compare.py, and RELIFT_VB_VSU_WRITES
 * one that gets a line "tick address value" per VSU write (ticks of the 5 MHz
 * base clock since power on). Returns the exit code.
 */
RL_RUNTIME_API int rl_vb_main(const rl_vb_program *p, int argc, char **argv);

#endif
