/** @file kernel_card.h
 * @brief Per-run BIOS memory-card descriptors and vblank request state.
 * The inserted image, dirty counter, and persistence belong to SIO/host.
 */
#ifndef RELIFT_PS1_KERNEL_CARD_H
#define RELIFT_PS1_KERNEL_CARD_H

#include <stdbool.h>
#include <stdint.h>

enum { PS1_CARD_FILE_BLOCKS = 15, PS1_CARD_DIRECTORY_BYTES = 36 * 128 };

typedef struct ps1_card_chain {
    uint8_t block[PS1_CARD_FILE_BLOCKS];
    uint32_t count, size;
} ps1_card_chain;

typedef struct ps1_card_fd {
    ps1_card_chain chain;
    uint64_t insertion, validated_at_raw;
    uint32_t pos, mode;
    uint8_t slot;
    bool stale;
} ps1_card_fd;

typedef struct ps1_card_request {
    uint64_t insertion, submitted_vblank, submitted_at_raw;
    uint32_t op, slot, fd, addr, size, sector;
    bool ignore_change, allow_format;
} ps1_card_request;

typedef struct ps1_card_bios {
    ps1_card_fd fd[16];
    uint32_t error, channel, find_mode;
    bool started, auto_format, ignore_change;
    uint8_t status[2];
    struct {
        uint64_t insertion, writes;
        uint8_t bytes[PS1_CARD_DIRECTORY_BYTES];
    } loaded[2];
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
int ps1_kernel_card_wait(rl_ctx *c, uint8_t *mem);
void ps1_kernel_card_vblank(rl_ctx *c, uint8_t *mem);

#endif