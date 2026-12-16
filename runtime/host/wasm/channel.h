/** @file channel.h
 * @brief The host channel of a WebAssembly program: video frames, audio samples and input, as framed
 * messages over two WASI files in the preopened directory /relift (out: guest to host, in: host to guest).
 * The program's own stdin, stdout and stderr stay untouched. A host that is not a file system (a browser
 * worker) answers path_open and fd_read/fd_write for those two paths itself and blocks the guest by
 * waiting on shared memory.
 *
 * A message is an 8-byte header (kind, three zero bytes, payload length as u32 little-endian) and the payload.
 * Guest to host: 'V' video (u16 width, u16 height, then width*height RGB bytes) and 'A' audio (u32 rate,
 * u16 channels, u16 zero, then signed 16-bit samples). Host to guest: 'K' input (u32 key mask).
 */
#ifndef RELIFT_HOST_WASM_CHANNEL_H
#define RELIFT_HOST_WASM_CHANNEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Opens /relift/out and /relift/in; false when the host gave none. */
bool rl_channel_open(void);
/** @brief Sends one RGB frame. False when the host went away. */
bool rl_channel_video(uint16_t width, uint16_t height, const uint8_t *rgb);
/** @brief Sends interleaved 16-bit samples. False when the host went away. */
bool rl_channel_audio(uint32_t rate, uint16_t channels, const int16_t *samples, size_t frames);
/** @brief Blocks for the next input message; false at the host's end of input. */
bool rl_channel_keys(uint32_t *mask);

#endif
