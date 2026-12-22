/**
 * @file ps1run.h
 * @brief The PlayStation program under the R3000A layer: the machine
 * (guests/ps1) bound to a scheduler CPU and a guest thread, the bus the
 * lifted code reaches every address that is not RAM through, the exception
 * entry of a guard, and the PS-EXE loader. Lifted code uses only
 * relift/ps1/run.h.
 *
 * There is no BIOS: a program starts at its entry point with the registers
 * the PS-EXE header gives, Status as the kernel leaves it for a game (kernel
 * mode, interrupts off, the GTE enabled, no BEV) and nothing else set up (HLE of the kernel comes
 * with the BIOS chunk). An exception goes to its vector, and a vector with
 * no lifted code is missed code and stops the guest with a report.
 */
#ifndef RELIFT_PS1_RUN_H_HOST
#define RELIFT_PS1_RUN_H_HOST

#include <relift/ps1/run.h>

#include "ps1.h"
#include "r3000a.h"

#include <relift/sched.h>

#include "kernel_card.h"

/** @brief What a PS-EXE header says. */
typedef struct rl_ps1_exe {
    /** @brief The initial program counter. */
    uint32_t pc;
    /** @brief The initial global pointer. */
    uint32_t gp;
    /** @brief The load address of the text. */
    uint32_t addr;
    /** @brief The size of the text in bytes. */
    uint32_t size;
    /** @brief The initial stack pointer (0: none). */
    uint32_t sp;
} rl_ps1_exe;

/**
 * @brief Reads the header of the PS-EXE in bytes (len long) and copies its
 * text to RAM of m at its load address. Returns false for bytes that are
 * not a PS-EXE or text that does not fit RAM.
 */
RL_RUNTIME_API bool rl_ps1_load_exe(rl_ps1 *m, const uint8_t *bytes, size_t len, rl_ps1_exe *out);

/** @brief The machine bound to the CPU. */
typedef struct rl_ps1_run {
    /** @brief The machine. */
    rl_ps1 *m;
    /** @brief The scheduler. */
    rl_sched *s;
    /** @brief The scheduler's CPU. */
    rl_sched_cpu *k;
    /** @brief The guest thread. */
    struct rl_thread *t;
    /** @brief Its context. */
    rl_ctx *c;
    /** @brief Where the program starts. */
    uint32_t entry;
    /** @brief Guest RAM buffers registered by B0 InitPad, with validated sizes. */
    uint8_t *pad_buf[2];
    uint32_t pad_len[2];
    bool pad_started;
    ps1_card_bios card_bios;
    /** @brief Stop at the next lifted scheduler checkpoint, returning exit status 0. */
    bool stop_requested;
    /** @brief When stop_on is set, a store of stop_value to physical address stop_addr ends the process with code 0 (rl_process_exit, which runs rl_at_process_exit functions; a test program's way to say it is done). */
    bool stop_on;
    /** @brief See stop_on. */
    uint32_t stop_addr;
    /** @brief See stop_on. */
    uint32_t stop_value;
} rl_ps1_run;

/** @brief Binds m to a new scheduler CPU and guest thread and sets the registers of the program x starts with. Returns 0 or -1. */
RL_RUNTIME_API int rl_ps1_run_init(rl_ps1_run *r, rl_ps1 *m, const rl_ps1_exe *x);
RL_RUNTIME_API int rl_ps1_run_unit(rl_ps1_run *r, rl_ps1 *m, const rl_ps1_exe *x, const rl_unit *unit);
/** @brief Runs the program until it ends or stops. Returns RL_OK or RL_PENDING. */
RL_RUNTIME_API int rl_ps1_run_start(rl_ps1_run *r);
/** @brief Frees what rl_ps1_run_init made (not the machine). */
RL_RUNTIME_API void rl_ps1_run_free(rl_ps1_run *r);

/** @brief Installs the kernel in C (kernel.c): the A0h, B0h and C0h call vectors, the syscall exception and the events. Called by rl_ps1_run_init. */
RL_RUNTIME_API void rl_ps1_kernel_install(void);

/** @brief The run the process is running (for the bus entries), or NULL. */
RL_RUNTIME_API rl_ps1_run *rl_ps1_run_current(void);

#endif
