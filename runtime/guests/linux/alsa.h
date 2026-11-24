/**
 * @file alsa.h
 * @brief The ALSA ioctls of an i386 guest (alsa.c): the guest's lifted
 * libasound talks to /dev/snd/pcmC*, controlC* with the i386 layouts, and the
 * host kernel wants its own.
 */
#ifndef RL_LINUX_ALSA_H
#define RL_LINUX_ALSA_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Runs the host ioctl req on buf (the host's own layout) for a context ctx. */
typedef int64_t lx_alsa_host_ioctl(void *ctx, unsigned long req, void *buf);

/** @brief Whether a guest request number is an ALSA one (type 'A' or 'U'). */
bool lx_alsa_request(uint32_t req);

/**
 * @brief Translates the guest's ioctl req with argument arg (a guest
 * address) to the host's layout, runs it through io, and translates the
 * result back. -ENOTTY for a request that is not translated, -EFAULT for a
 * bad guest address, else io's result.
 */
int64_t lx_alsa_ioctl_with(lx_alsa_host_ioctl *io, void *ctx, uint8_t *mem, uint32_t req, uint64_t arg);

/** @brief lx_alsa_ioctl_with over the host descriptor host_fd. */
int64_t lx_alsa_ioctl(int host_fd, uint8_t *mem, uint32_t req, uint64_t arg);

#endif
