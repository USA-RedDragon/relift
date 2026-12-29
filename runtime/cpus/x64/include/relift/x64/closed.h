#ifndef RELIFT_X64_CLOSED_H
#define RELIFT_X64_CLOSED_H
#include <stddef.h>
#include <stdint.h>
typedef struct {
    uint64_t address, length;
} rl_x64_span;
const char *rl_x64_closed_run(const unsigned char *image, uint64_t base, size_t size, uint64_t entry,
                              uint64_t slot, const rl_x64_span *spans, size_t count, uint32_t *status);
#endif
