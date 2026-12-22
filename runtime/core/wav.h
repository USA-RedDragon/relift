/** @file wav.h
 * @brief RIFF/WAVE serialization of interleaved signed PCM16 samples.
 */
#ifndef RELIFT_WAV_H
#define RELIFT_WAV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <relift/abi_core.h>

/** @brief Maximum whole frames in a PCM16 RIFF file, or zero for invalid channels. */
uint32_t rl_wav_max_frames(uint32_t channels);
/** @brief Writes the PCM header at the current stream position; does not seek or flush. */
bool rl_wav_write_header(FILE *file, uint32_t rate, uint32_t channels, uint64_t frames);
/** @brief Includes trailing chunk bytes in the RIFF length, but not the PCM data length. */
bool rl_wav_write_header_with_tail(FILE *file, uint32_t rate, uint32_t channels,
                                   uint64_t frames, uint32_t tail_bytes);
/** @brief Appends interleaved little-endian PCM16 samples. */
bool rl_wav_write_pcm(FILE *file, uint32_t channels, const int16_t *pcm, size_t frames);
/** @brief Writes a complete PCM16 WAV file. pcm may be NULL when frames is zero. */
RL_RUNTIME_API bool rl_wav_write(const char *path, uint32_t rate, uint32_t channels, const int16_t *pcm, size_t frames);

#endif
