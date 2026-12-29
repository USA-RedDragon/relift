#ifndef RELIFT_X64_CLOSED_H
#define RELIFT_X64_CLOSED_H
#include <stddef.h>
#include <stdint.h>
typedef struct {
    uint64_t address, length;
} rl_x64_span;
typedef struct {
    uint64_t slot, pc, depth;
    int (*call)(void *, uint64_t *);
    void *opaque;
    int pending, resumed;
    uint64_t limit, sp, low, high;
    const char *(*attach)(void *, uintptr_t, uintptr_t);
    void (*detach)(void *);
} rl_x64_scalar;
const char *rl_x64_closed_run(const unsigned char *image, uint64_t base, size_t size, uint64_t entry,
                              uint64_t slot, const rl_x64_span *spans, size_t count, rl_x64_scalar *scalar, uint32_t *status);
#endif
