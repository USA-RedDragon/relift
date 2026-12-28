/**
 * @file ctrmain.h
 * @brief The program entry of a lifted Nintendo 3DS program (program.c,
 * written by guests/3ds/guest program.rs).
 */
#ifndef RELIFT_3DS_CTRMAIN_H
#define RELIFT_3DS_CTRMAIN_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>

/** @brief A segment of the code set: guest address, size in memory, the bytes it starts with and its MemPerm bits. */
typedef struct rl_3ds_segment {
    uint32_t addr;
    uint32_t size;
    const uint8_t *bytes;
    uint32_t len;
    uint32_t perm;
} rl_3ds_segment;

/**
 * @brief A shared font the user dumped from their own console (game.font), as relift-3ds-formats' shared_font
 * module makes it ready: a BCFNT whose pointers are file offsets, the offsets of those pointer words, and the
 * region word of the block's header.
 */
typedef struct rl_3ds_font {
    const uint8_t *bytes;
    uint32_t size;
    const uint32_t *pointers;
    uint32_t pointer_count;
    uint32_t region;
} rl_3ds_font;

/** @brief An import-pinned upload. The image is a Teak dispatcher table or
 * NULL for a mixer or rejected component with its preflight reason. */
typedef struct rl_3ds_dsp {
    const char *digest;
    uint32_t size;
    const void *image;
    const char *reason;
    uint8_t *reported;
    uint8_t invalid;
} rl_3ds_dsp;

typedef struct rl_3ds_identity {
    uint64_t program_id;
    uint8_t product_code[16];
    uint16_t maker_code, remaster_version;
} rl_3ds_identity;

/** @brief What program.c gives rl_3ds_main. */
typedef struct rl_3ds_program {
    /** @brief The title, for reports. */
    const char *title;
    /** @brief Identity of the canonical project directory, independent of the display title. */
    const char *project;
    const rl_unit *const *units;
    uint32_t unit_count;
    /** @brief The code set: text, rodata, data with bss. */
    const rl_3ds_segment *segments;
    uint32_t segment_count;
    /** @brief The main thread's entry (bit 0 set in Thumb state), priority and stack size. */
    uint32_t entry;
    int32_t priority;
    uint32_t stack_size;
    /** @brief The services the program may ask srv: for (the exheader's list), or NULL for any (a 3DSX). */
    const char *const *services;
    uint32_t service_count;
    /** @brief The host file holding the program's level 3 RomFS image, or NULL for none. */
    const char *romfs;
    /** @brief Terminated by a NULL digest. */
    const rl_3ds_dsp *uploads;
    /** @brief The user's shared font, or NULL for relift's own. */
    const rl_3ds_font *font;
    const rl_3ds_identity *identity;
} rl_3ds_program;

/**
 * @brief Runs the program headless until it exits: maps its code set, starts
 * its main thread and returns the process's exit code (0 after
 * svcExitProcess, RL_EXIT_SOFTWARE after a stop report). Options:
 * --debug-out FILE (also write svcOutputDebugString text to FILE, '-' for
 * stdout), --headless (the default, accepted for the other guests' callers),
 * and the runtime's --relift-set and --relift-settings.
 */
RL_RUNTIME_API int rl_3ds_main(const rl_3ds_program *p, int argc, char **argv);

typedef enum rl_3ds_model {
    RL_3DS_MODEL_DEFAULT,
    RL_3DS_MODEL_OLD,
    RL_3DS_MODEL_NEW,
} rl_3ds_model;

typedef struct rl_3ds_launch {
    rl_3ds_model model;
    uint8_t new_exclusive;
    uint8_t new_mode;
    uint8_t cpu_config;
    const char *input_kind;
} rl_3ds_launch;

RL_RUNTIME_API int rl_3ds_main_with_launch(const rl_3ds_program *p, const rl_3ds_launch *launch, int argc, char **argv);

#endif
