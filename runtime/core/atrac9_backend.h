/** @file atrac9_backend.h
 * @brief Boundary between the shared stream API and the optional host implementation.
 */
#ifndef RELIFT_ATRAC9_BACKEND_H
#define RELIFT_ATRAC9_BACKEND_H

#include <relift/atrac9.h>

typedef struct rl_atrac9_backend {
    rl_atrac9 *(*open)(const uint8_t *config);
    int32_t (*decode)(rl_atrac9 *d, const uint8_t *data, int16_t *pcm);
    bool (*reset)(rl_atrac9 *d);
    void (*close)(rl_atrac9 *d);
} rl_atrac9_backend;

struct rl_atrac9 {
    const rl_atrac9_backend *backend;
    rl_atrac9_info info;
};

const rl_atrac9_backend *rl_host_atrac9_backend(void);

#endif
