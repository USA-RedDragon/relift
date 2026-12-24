/**
 * @file psp.h
 * @brief The PlayStation Portable under the Allegrex layer, with no
 * firmware: the scratchpad (16 KiB at 0x00010000), VRAM (2 MiB at
 * 0x04000000, plain memory for now) and main RAM (32 MiB at 0x08000000) at
 * their physical addresses in one memory window, the kernel and uncached
 * mirrors folded by the lifter's address mask (0x1FFFFFFF), and the firmware
 * functions a module imports served high-level (rl_psp_hle). No firmware
 * code runs.
 *
 * Facts: the pspsdk headers (BSD) and the PSP developer wiki.
 */
#ifndef RELIFT_PSP_H
#define RELIFT_PSP_H

#include <relift/psp/run.h>

#include "allegrex.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The scratchpad. */
#define RL_PSP_SCRATCHPAD 0x00010000u
/** @brief The scratchpad's size. */
#define RL_PSP_SCRATCHPAD_SIZE 0x4000u
/** @brief VRAM. */
#define RL_PSP_VRAM 0x04000000u
/** @brief VRAM's size. */
#define RL_PSP_VRAM_SIZE 0x200000u
/** @brief Main RAM. */
#define RL_PSP_RAM 0x08000000u
/** @brief Main RAM's size. */
#define RL_PSP_RAM_SIZE 0x02000000u
/** @brief The physical address mask of every segment (kernel, user, uncached). */
#define RL_PSP_PHYS_MASK 0x1FFFFFFFu
/** @brief The memory window lifted code gets: physical addresses up to the end of RAM, and room for an 8-byte access. */
#define RL_PSP_MEM_SIZE (RL_PSP_RAM + RL_PSP_RAM_SIZE + 16u)

/** @brief Receives what the program writes to a file descriptor (1 stdout, 2 stderr). */
typedef void rl_psp_sink(void *user, int fd, const uint8_t *bytes, size_t n);

/** @brief The machine. */
typedef struct rl_psp rl_psp;

/** @brief A new machine with zeroed memory, or NULL. */
RL_RUNTIME_API rl_psp *rl_psp_create(void);
/** @brief Frees the machine. */
RL_RUNTIME_API void rl_psp_destroy(rl_psp *m);
/** @brief The memory window (physical addresses). */
RL_RUNTIME_API uint8_t *rl_psp_mem(rl_psp *m);
/** @brief Sets where the program's writes to stdout and stderr go (default: the host's). */
RL_RUNTIME_API void rl_psp_set_sink(rl_psp *m, rl_psp_sink *sink, void *user);
/** @brief Whether len bytes at virtual address va are plain memory. */
RL_RUNTIME_API bool rl_psp_plain(uint32_t va, uint32_t len);
/**
 * @brief Copies a relocated module image (as relift-psp relocated it when it
 * lifted the module) to virtual address base. Returns false when it is not
 * in plain memory.
 */
RL_RUNTIME_API bool rl_psp_load_image(rl_psp *m, uint32_t base, const uint8_t *bytes, size_t len);
/**
 * @brief Mounts the host directory dir as the PSP device dev ("ms0:",
 * "umd0:", "disc0:", "host0:"), lowercase with its colon. Returns false when
 * every mount slot is taken.
 */
RL_RUNTIME_API bool rl_psp_mount(rl_psp *m, const char *dev, const char *dir);
/**
 * @brief Runs the module's entry (module_start or e_entry) as the kernel's
 * first thread (priority 0x20, its stack allocated at the top of the user
 * partition) on the calling host thread, with gp and no arguments; the
 * threads it starts run on fibers of the same host thread. Does not return
 * once the kernel runs: sceKernelExitGame ends the process through
 * rl_process_exit, as does a stop, or the end of the last thread. Returns
 * RL_PENDING when the run could not start.
 */
RL_RUNTIME_API int rl_psp_run_unit(rl_psp *m, uint32_t entry, uint32_t gp, const rl_unit *unit);

#endif
