/**
 * @file vitamain.h
 * @brief The program entry of a lifted PS Vita module (program.c, written by
 * guests/vita/stage).
 */
#ifndef RELIFT_VITA_VITAMAIN_H
#define RELIFT_VITA_VITAMAIN_H

#include <relift/abi_core.h>

#include <stddef.h>
#include <stdint.h>

/** @brief A loadable segment at its run address: size in memory, the bytes it starts with, and whether it is code. */
typedef struct rl_vita_segment {
    uint32_t addr;
    uint32_t size;
    const uint8_t *bytes;
    uint32_t len;
    uint32_t exec;
} rl_vita_segment;

/** @brief An import of the module: library and function NID and their names (NULL when the NID database has none). */
typedef struct rl_vita_import_name {
    uint32_t lib_nid;
    uint32_t fn_nid;
    const char *library;
    const char *function;
} rl_vita_import_name;

/** @brief What program.c gives rl_vita_main. */
typedef struct rl_vita_program {
    /** @brief The title, for reports. */
    const char *title;
    const rl_unit *const *units;
    uint32_t unit_count;
    /** @brief The module's segments, relocated to their run addresses. */
    const rl_vita_segment *segments;
    uint32_t segment_count;
    /** @brief module_start's address (bit 0 set in Thumb state), or 0 for none. */
    uint32_t module_start;
    /** @brief The module's imports with their names. */
    const rl_vita_import_name *imports;
    uint32_t import_count;
    /** @brief The host folder app0: reads (the imported app tree), or NULL for none. */
    const char *app_dir;
} rl_vita_program;

/**
 * @brief Runs the module headless until its process ends: maps its segments,
 * runs module_start on the main thread and returns the process's exit code
 * (sceKernelExitProcess's, 0 when the last thread ends, RL_EXIT_SOFTWARE
 * after a stop report). Options: --debug-out FILE (debug output such as
 * sceClibPrintf also goes to FILE, '-' for stdout), --headless (the default)
 * and the runtime's --relift-set and --relift-settings.
 */
RL_RUNTIME_API int rl_vita_main(const rl_vita_program *p, int argc, char **argv);

#endif
