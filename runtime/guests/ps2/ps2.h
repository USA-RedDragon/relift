/**
 * @file ps2.h
 * @brief The PlayStation 2's EE side under the R5900 layer, with no BIOS:
 * main RAM and the scratchpad, the EE registers a program without the GS,
 * VU micro mode or DMA transfers touches (timers, the DMAC's status, VU
 * memory), the EE kernel's system calls as high-level code (the kernel's
 * thread and heap setup, semaphores, interrupt and DMAC handlers, the SIF
 * registers and DMA), and the IOP side of the SIF command and RPC protocol
 * for what EE programs ask of the IOP's resident modules: the command
 * layer's setup and the fileio server's write to stdout and stderr. No IOP
 * code runs.
 *
 * Facts: the EE Core User's Manual, ps2tek, and ps2sdk's EE kernel and IOP
 * sifcmd/sifrpc/fileio sources and headers (behavior only).
 */
#ifndef RELIFT_PS2_H
#define RELIFT_PS2_H

#include <relift/ps2/run.h>

#include "r5900.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Main RAM. */
#define RL_EE_RAM_SIZE 0x02000000u
/** @brief The scratchpad, mapped after RAM in the lifted code's memory window. */
#define RL_EE_SPR_SIZE 0x4000u
/** @brief The memory window lifted code gets: RAM, the scratchpad and room for a 16-byte access at its end. */
#define RL_EE_MEM_SIZE (RL_EE_RAM_SIZE + RL_EE_SPR_SIZE + 16u)

/** @brief Receives what the program writes to a file descriptor (1 stdout, 2 stderr). */
typedef void rl_ee_sink(void *user, int fd, const uint8_t *bytes, size_t n);

/** @brief The machine. */
typedef struct rl_ee rl_ee;

/** @brief A new machine with zeroed memory, or NULL. */
RL_RUNTIME_API rl_ee *rl_ee_create(void);
/** @brief Frees the machine. */
RL_RUNTIME_API void rl_ee_destroy(rl_ee *m);
/** @brief The memory window (RAM at 0, then the scratchpad). */
RL_RUNTIME_API uint8_t *rl_ee_mem(rl_ee *m);
/** @brief Sets where the program's writes to stdout and stderr go (default: the host's). */
RL_RUNTIME_API void rl_ee_set_sink(rl_ee *m, rl_ee_sink *sink, void *user);
/**
 * @brief Copies the PT_LOAD segments of the EE ELF in bytes (len long) to
 * RAM (bss zeroed) and gives its entry point. Returns false for bytes that
 * are not a 32-bit little-endian MIPS ELF or segments outside RAM.
 */
RL_RUNTIME_API bool rl_ee_load_elf(rl_ee *m, const uint8_t *bytes, size_t len, uint32_t *entry);
/**
 * @brief Runs the program from entry on a new guest thread of the calling
 * host thread, as the kernel starts an ELF (kernel thread state, no
 * arguments). Returns RL_OK, or RL_PENDING when the guest stopped; a
 * program's Exit ends the process through rl_process_exit with its code.
 */
RL_RUNTIME_API int rl_ee_run(rl_ee *m, uint32_t entry);
RL_RUNTIME_API int rl_ee_run_unit(rl_ee *m, uint32_t entry, const rl_unit *unit);

/** @brief The machine of the running guest thread (for the kernel). */
RL_RUNTIME_API rl_ee *rl_ee_current(void);

#endif
