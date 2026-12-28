/** @file atrac9.h
 * @brief Optional ATRAC9 decoder. Each call consumes one complete superframe.
 */
#ifndef RELIFT_ATRAC9_H
#define RELIFT_ATRAC9_H

#include <relift/abi_core.h>
#include <stdbool.h>
#include <stdint.h>

/** @brief Sample rate, interleaved channel count, compressed bytes and PCM frames per superframe. */
typedef struct rl_atrac9_info {
    uint32_t rate, channels, bytes, frames;
} rl_atrac9_info;

typedef struct rl_atrac9 rl_atrac9;

/** @brief Whether this build includes the decoder. */
RL_RUNTIME_API bool rl_atrac9_available(void);
/** @brief Open a fresh stream from its four configuration bytes, or return null. */
RL_RUNTIME_API rl_atrac9 *rl_atrac9_open(const uint8_t *config, uint32_t len);
/** @brief Immutable stream parameters, valid until close. */
RL_RUNTIME_API const rl_atrac9_info *rl_atrac9_get_info(const rl_atrac9 *d);
/** @brief Write interleaved s16 PCM and return frames per channel. Errors return a negative value without output.
 * Invalid lengths and capacities leave the stream intact. A parse error clears history, so the next valid
 * superframe decodes as on a fresh stream. Callers must propagate the error rather than synthesizing silence.
 */
RL_RUNTIME_API int32_t rl_atrac9_decode(rl_atrac9 *d, const uint8_t *data, uint32_t len, int16_t *pcm, uint32_t capacity);
/** @brief Clear overlap and frame history, retaining the configuration. */
RL_RUNTIME_API bool rl_atrac9_reset(rl_atrac9 *d);
/** @brief Release a stream. Null is allowed. */
RL_RUNTIME_API void rl_atrac9_close(rl_atrac9 *d);

#endif
