/** @file kernel_card.h
 * @brief Per-run BIOS memory-card descriptors and vblank request state.
 * The inserted image, dirty counter, and persistence belong to SIO/host.
 */
#ifndef RELIFT_PS1_KERNEL_CARD_H
#define RELIFT_PS1_KERNEL_CARD_H

#include <stdbool.h>
#include <stdint.h>

typedef struct ps1_card_fd {
    uint64_t insertion, opened_at_write;
    uint32_t pos, mode;
    uint8_t slot, head;
} ps1_card_fd;

typedef struct ps1_card_request {
    uint64_t insertion, submitted_vblank, submitted_at_write;
    uint32_t op, slot, fd, addr, size, sector;
} ps1_card_request;

typedef struct ps1_card_bios {
    ps1_card_fd fd[16];
    uint32_t error;
    bool started;
    struct {
        uint64_t insertion;
        char pattern[21];
        uint8_t slot, next;
    } dir;
    ps1_card_request pending;
} ps1_card_bios;

/* The kernel's internal event delivery preserves the interrupted/calling ABI. */
void ps1_kernel_signal(rl_ctx *c, uint8_t *mem, uint32_t cls, uint32_t spec);
void ps1_kernel_enable_card_irq(rl_ctx *c);
bool ps1_kernel_card_call(rl_ctx *c, uint8_t *mem, char vector, uint32_t fn);
void ps1_kernel_card_vblank(rl_ctx *c, uint8_t *mem);

#endif
