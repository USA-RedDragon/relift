/**
 * @file mods.h
 * @brief Bundled code mods: mods the game repo declares, built into the
 * binary and switched on or off at start, live ones also while the game runs
 * (rl_mods_frame).
 *
 * relift lifts every function bundled mods patch once, with each mod's code as alternative instructions at the
 * addresses it writes: the function reads the mods' on flags once where a call starts (rl_mods_words) and runs the
 * instructions of the mods that are on for the whole call. Each mod is a bool game setting (relift/settings.h) the
 * build declares. At start, after the settings are read, the guest layer calls rl_mods_choose, which reads each mod's
 * setting, refuses two exclusive mods on together and publishes the flags; then rl_mods_each_data gives it the bytes
 * the mods that are on write into guest memory, in mod order.
 *
 * Any number of mods may patch or hook one function: each hook is in the function's one lifted copy
 * (in the mods' declared order) and returns at once while its mod is off (rl_mod_on).
 */
#ifndef RELIFT_MODS_H
#define RELIFT_MODS_H

#include <relift/abi_core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Existing mods/ beside the executable, unless launcher paths or RELIFT_MODS (even empty) override it. */
RL_RUNTIME_API bool rl_mods_default_dir(char *out, size_t cap);

/** @brief Bytes a mod writes into guest memory when it is on. */
typedef struct rl_mod_data {
    /** @brief Guest address. */
    uint64_t addr;
    /** @brief Number of bytes. */
    uint32_t size;
    /** @brief The bytes. */
    const uint8_t *bytes;
} rl_mod_data;

/** @brief One bundled mod. */
typedef struct rl_mod {
    /** @brief Its bool setting's key (`mod.<name>`). */
    const char *key;
    /** @brief Number of entries in data. */
    uint32_t data_count;
    /** @brief What it writes, in patch order. */
    const rl_mod_data *data;
    /** @brief Nonzero: switched on and off while the game runs (`apply = "live"`), at frame boundaries. */
    uint32_t live;
    /** @brief NULL-terminated list of hook names and resolved guest addresses, or NULL for no hooks. */
    const char *const *hooks;
} rl_mod;

/** @brief First word of the table, deliberately outside the legacy range of mod counts (16-bit indices).
 * Change the tag and the link symbol together with the generator whenever a bundled record layout changes. */
#define RL_MODS_ABI_V1 UINT32_C(0x524d0001)
/** @brief Symbol the generated program must link against, independent of the generator that wrote mods.c. */
#define RL_MODS_BUNDLED rl_mods_bundled_v1

/** @brief Every bundled mod of a binary. */
typedef struct rl_mods {
    /** @brief Check this word before reading anything else, even count. */
    uint32_t abi;
    /** @brief Stride of the array the generator compiled. */
    uint32_t mod_size;
    /** @brief Number of mods. */
    uint32_t count;
    /** @brief The mods, in their declared order. */
    const rl_mod *mods;
    /** @brief Number of exclusive pairs. */
    uint32_t exclusive_count;
    /** @brief Pairs of mod indices that cannot be on together, two entries per pair. */
    const uint16_t *exclusive;
} rl_mods;

/** @brief Check a non-null bundled table before reading its count or entries. Logs a rebuild hint on mismatch. */
RL_RUNTIME_API bool rl_mods_valid_layout(const rl_mods *m);

/**
 * @brief Chooses which mods are on, from their settings, and publishes their flags. on, when not NULL, receives one
 * flag per mod. Returns 0, or -1 after logging a layout mismatch or two exclusive mods being on.
 */
RL_RUNTIME_API int rl_mods_choose(const rl_mods *m, bool *on);

/** @brief One consistent set of on flags for every mod, as published by one start or one live switch. */
typedef struct rl_mod_snapshot rl_mod_snapshot;

/**
 * @brief The newest snapshot, NULL before rl_mods_choose. It never changes and stays valid until at least 64 newer ones
 * are published, so read what you need from it at once. Lock-free, any thread. Use it when several mods' flags must
 * be read together; a sequence of rl_mod_on calls may span a switch.
 */
RL_RUNTIME_API const rl_mod_snapshot *rl_mods_snapshot(void);
/** @brief Whether mod index is on in s; false for a NULL s or an index past the count. */
RL_RUNTIME_API bool rl_mod_snapshot_on(const rl_mod_snapshot *s, uint32_t index);
/** @brief The number of mods s covers (0 for NULL). */
RL_RUNTIME_API uint32_t rl_mod_snapshot_count(const rl_mod_snapshot *s);

/** @brief Whether bundled mod index (its place in rl_mods.mods) is on now; false before rl_mods_choose. Lock-free. */
RL_RUNTIME_API bool rl_mod_on(uint32_t index);

/** @brief Called by rl_mods_each_data for each write of a mod that is on. */
typedef void rl_mod_write_fn(void *user, uint64_t addr, const uint8_t *bytes, uint32_t size);

/** @brief Calls write for every rl_mod_data of the mods on, in mod order. */
RL_RUNTIME_API void rl_mods_each_data(const rl_mods *m, const bool *on, rl_mod_write_fn *write, void *user);

/** @brief Reads size bytes of guest memory at addr into bytes (the guest layer's, for rl_mods_attach). */
typedef void rl_mod_read_fn(void *user, uint64_t addr, uint8_t *bytes, uint32_t size);

/**
 * @brief Chooses the mods at start as rl_mods_choose does, keeps the guest bytes every mod's data covers (read before
 * any is written), writes the data of the mods on, and keeps m for rl_mods_frame, which switches the live mods
 * (rl_mod.live) while the game runs. Returns as rl_mods_choose.
 */
RL_RUNTIME_API int rl_mods_attach(const rl_mods *m, rl_mod_read_fn *read, rl_mod_write_fn *write, void *user);

/**
 * @brief The frame boundary of the live mods, after rl_settings_frame: each live mod whose setting changed is switched
 * on or off. A new flag snapshot is published for the new set (a call already running
 * finishes with the mods it started with), the data of mods turned off is returned to the game's bytes and the data of the
 * mods on is written again in mod order, and rl_mod_on and the mod's pad filters follow. A mod turned on beside one
 * it is exclusive with stays off and its setting is set back to off, with a warning. Called by the core when the guest
 * presents a frame; does nothing before rl_mods_attach. Returns the number of mods switched.
 */
RL_RUNTIME_API uint32_t rl_mods_frame(void);

/**
 * @brief A mod's log line: printf-style text logged at info level under the tag `mod`, as the runtime's own lines,
 * so it reaches the log file, stderr and a diagnostic snapshot. For a mod's trace and debug output (what a tool did,
 * what the game answered); a mod that logs every frame should do it only while one of its settings asks. Any thread.
 */
/** @brief Maps size bytes (a whole number of the guest's pages) of fresh readable and writable guest memory and returns
 * their guest address, 0 when none is left. The guest layer sets it (rl_mods_set_memory); it backs relift_guest_memory. */
typedef uint64_t rl_mod_memory_fn(uint64_t size);

/** @brief Sets where relift_guest_memory takes its memory from (the guest layer, at start). NULL: none. */
RL_RUNTIME_API void rl_mods_set_memory(rl_mod_memory_fn *fn);

/**
 * @brief size bytes of zeroed guest memory, 16-byte aligned, that live until the program ends: for data a mod hands the
 * game that must outlive the hook (strings an event reads later, a request block). Its guest address, 0 when the guest
 * layer has none to give. Never freed: take it once (a static) and reuse it. Any thread.
 */
RL_RUNTIME_API uint64_t relift_guest_memory(uint64_t size);

/** @brief Whether debug.input_record is writing a recording now. */
RL_RUNTIME_API bool relift_recording(void);
/**
 * @brief Adds a note to the input recording at this frame: `#<frame> <tag> <text>`, printf-style text (commas and
 * line breaks become spaces), the tag one word. For the state a replay must reach at that frame, such as the player's
 * position, which a playback of the recording hands back with relift_record_expected. Nothing while not recording.
 */
RL_RUNTIME_API void relift_record_note(const char *tag, const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
/**
 * @brief While the input script plays a recording: the text of the newest note with this tag at or before the
 * current frame, copied to out (size bytes), and its frame in *frame; false when there is none. A note is handed back
 * once: the next call is false until a newer note of the tag is reached.
 */
RL_RUNTIME_API bool relift_record_expected(const char *tag, char *out, size_t size, uint64_t *frame);

RL_RUNTIME_API void relift_log(const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

/** @brief Forgets the mods of rl_mods_attach and turns every mod off (tests). */
RL_RUNTIME_API void rl_mods_reset(void);

#endif
