/** @file channel.h
 * @brief The host channel of a WebAssembly program: video frames, audio samples and input, as framed
 * messages over two WASI files in the preopened directory /relift (out: guest to host, in: host to guest).
 * The program's own stdin, stdout and stderr stay untouched. A host that is not a file system (a browser
 * worker) answers path_open and fd_read/fd_write for those two paths itself and blocks the guest by
 * waiting on shared memory.
 *
 * A message is an 8-byte header (kind, three zero bytes, payload length as u32 little-endian) and the payload.
 * Guest to host: 'V' video (u16 width, u16 height, then width*height RGB bytes) and 'A' audio (u32 rate,
 * u16 channels, u16 zero, then signed 16-bit samples), and 'H' motor state (u8 player, low and high duties). Host to guest: 'K' frame request (u32 pen data or zero), 'E' input event (four i32, menu_wire.h, handled before the next 'K'). Guest to host also: 'M' menu overlay and 'P' picture place.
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
/** @brief Sets what gets each 'E' event (16 bytes, menu_wire.h) the host sends before a frame word. */
void rl_channel_on_event(void (*fn)(const uint8_t event[16]));
/** @brief Registers the callback for a zero-payload 'F' save flush before the next 'K'. */
void rl_channel_on_flush(void (*fn)(void));
/** @brief Flushes dirty game data from an explicit host request or an in-game menu action. */
void rl_channel_flush(void);
/** @brief Sends the guest display cadence as a 'T' packet containing a u32 Hz value. */
bool rl_channel_timing(uint32_t hz);
/** @brief Sends a fractional cadence as two little-endian u32s: clocks per second and clocks per picture. */
bool rl_channel_timing_ratio(uint32_t clock_hz, uint32_t clocks);
/** @brief Sends player and both motor duties as a three-byte H packet. */
bool rl_channel_rumble(uint8_t player, uint8_t low, uint8_t high);
/** @brief Asks the browser to enable or release relative mouse routing. */
bool rl_channel_relative_mouse(bool enabled);
/** @brief Sends the menu overlay ('M', menu_wire.h) payload. False when the host went away. */
bool rl_channel_overlay(const uint8_t *payload, size_t size);
/** @brief Requests that the page open a UTF-8 HTTPS URL ('U' message, without NUL). */
bool rl_channel_open_url(const char *url);
bool rl_channel_transfer_picker(uint8_t port);
/** @brief Sends where the picture goes inside the overlay's window ('P': four u16 x, y, w, h in window pixels; zeros: the host's own fit). */
bool rl_channel_picture(uint16_t x, uint16_t y, uint16_t w, uint16_t h);
/** @brief Blocks for the next input message; false at the host's end of input. */
bool rl_channel_keys(uint32_t *pen);

/** @brief Process input events up to the next frame request on a host without a pen. */
static inline bool rl_channel_frame(void)
{
    uint32_t unused;
    return rl_channel_keys(&unused);
}

#endif
