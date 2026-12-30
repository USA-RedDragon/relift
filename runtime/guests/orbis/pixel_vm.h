#ifndef RELIFT_ORBIS_PIXEL_VM_H
#define RELIFT_ORBIS_PIXEL_VM_H

#include <stddef.h>
#include <stdint.h>

/** @brief Linear R32_UINT view. Pitch is in bytes. Both host buffers are
 * private, disjoint and pitch * height bytes long. Keep before unchanged
 * until publication and provide the readback at the same pitch in after.
 */
typedef struct rl_pixel_output {
    uint64_t addr;
    size_t pitch, width, height;
    uint8_t *before;
    const uint8_t *after;
} rl_pixel_output;

typedef struct rl_pixel_vm {
    rl_pixel_output out[2];
    uint64_t generation;
    unsigned count;
} rl_pixel_vm;

/** @brief For ordered, input-free draws only. No VM lock or guest pointer
 * escapes preload. Abandon on draw failure; publish consumes the snapshot,
 * including on failure. Any intervening mapping operation vetoes commit.
 */
const char *rl_pixel_preload(rl_pixel_vm *vm, const rl_pixel_output *out, unsigned count);
const char *rl_pixel_publish(rl_pixel_vm *vm);

#endif
