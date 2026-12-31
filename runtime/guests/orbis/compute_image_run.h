/** @file compute_image_run.h
 * @brief One private, independent R32ui compute dispatch. */
#ifndef RELIFT_ORBIS_COMPUTE_IMAGE_RUN_H
#define RELIFT_ORBIS_COMPUTE_IMAGE_RUN_H

#include "compute_image_check.h"

/** @brief Trusted AOT main and matching metadata, not guest SPIR-V. Set
 * local_size to the flattened LocalSize.x (y=z=1), grid to group counts.
 * The immutable witness and complete padded private snapshots must come
 * from one successful check under the same VM lock. Unused slots are
 * NULL/zero. Enter with no locks, after rl_orbis_compute_require at startup.
 * cancelled must be a nonblocking sticky predicate. Optional cpu_ns reads
 * process CPU time for phase measurements. */
typedef struct {
    const rl_ci_witness *witness;
    const uint8_t *snapshot[2];
    size_t bytes[2];
    const uint32_t *spv;
    size_t spv_bytes;
    uint32_t grid[3], local_size, input_words;
    bool sampled, storage;
    bool (*cancelled)(void);
    uint64_t (*cpu_ns)(void);
} rl_ci_request;

typedef struct {
    uint8_t *bytes;
    size_t size;
    uint64_t gather, upload, wait, scatter;
} rl_ci_result;

/** @brief NULL means success. On store success free result->bytes after
 * use; otherwise no bytes escape. Supply a fresh output. Not authority to
 * publish: recheck ownership, ordering, cancellation and loss at commit. */
const char *rl_ci_run(const rl_ci_request *request, rl_ci_result *result);

#endif
