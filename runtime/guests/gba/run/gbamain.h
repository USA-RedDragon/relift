/**
 * @file gbamain.h
 * @brief The program entry of a lifted Game Boy Advance ROM (program.c,
 * written by guests/gba/guest program.rs).
 */
#ifndef RELIFT_GBA_MAIN_H
#define RELIFT_GBA_MAIN_H

#include <relift/abi_core.h>
#include <relift/mods.h>

#include <stddef.h>
#include <stdint.h>

/** @brief A lifted function in work RAM: its entry (bit 0 set in Thumb state) and the unit it was lifted from there. */
typedef struct rl_gba_variant {
    uint32_t at;
    uint32_t unit;
    rl_fn fn;
} rl_gba_variant;

/** @brief What program.c gives rl_gba_main. */
typedef struct rl_gba_program {
    const uint8_t *rom;
    size_t rom_len;
    const rl_unit *const *units;
    uint32_t unit_count;
    /** @brief The title, for reports. */
    const char *title;
    /** @brief The path of the ROM the project imported, which names the save (rl_gba_save_path); "" for none. */
    const char *rom_path;
    /** @brief The save file to read and write unless --save or --no-save says otherwise, before the one rom_path names; "" for none. */
    const char *save;
    /** @brief Every lifted function in work RAM, sorted by at and unit: where code that finds other bytes than it was lifted from goes on. */
    const rl_gba_variant *variants;
    uint32_t variant_count;
    /** @brief Optional hook-only bundled mod table. */
    const rl_mods *mods;
} rl_gba_program;

/**
 * @brief Runs the ROM in a window (the SDL3 backend when built and a display
 * exists) or headless. Options: --headless, --frames N (stop at the end of
 * the Nth frame and print the frame count, the frame hash as
 * rl_gba_frame_hash gives it, the registers and memory hashes), --dump
 * PREFIX (with --frames: also write work RAM, palette, VRAM and OAM to
 * PREFIX.ewram and so on), --png FILE
 * (the last frame at exit), --png-dir DIR with --png-every N (every Nth
 * frame), --save FILE (the backup file instead of the one rl_gba_save_path
 * names), --no-save, --stats (counters on stderr), and the runtime's
 * --relift-set and --relift-settings. The backup loads at start, is written
 * a second after the game last changed it and at exit.
 */
RL_RUNTIME_API int rl_gba_main(const rl_gba_program *p, int argc, char **argv);

#endif
