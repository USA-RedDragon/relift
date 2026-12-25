/**
 * @file kbd.h
 * @brief The keyboard interface of the PC-98: a uPD8251A at ports 41h
 * (data) and 43h (status/mode/command) wired to IRQ1, and the keyboard's
 * scan code protocol, ported from neetan's i8251_keyboard.rs (BSD-3-Clause,
 * see NOTICE-neetan).
 *
 * The keyboard sends one byte per key event: the key's scan code (0-7Fh) on
 * make and the same code with bit 7 set on break. Bytes arrive at 19200
 * baud, 11 bits a frame (572917 ns). Received bytes wait in a 16-byte
 * queue; the receive-ready flag and IRQ1 hold until the CPU reads the data
 * port, then the next byte follows one frame later. The keyboard reset
 * handshake is the command register's SBRK bit going 1 to 0: the 8251 and
 * queue reset and every key still held is sent again as a make code. The
 * first control-port write after a reset or an internal reset (command bit
 * 6) is the mode byte.
 *
 * The host reports key events with rl_pc98_kbd_key; time is nanoseconds since
 * reset, monotonic, delivered by rl_pc98_kbd_run.
 */
#ifndef RELIFT_PC98_KBD_H
#define RELIFT_PC98_KBD_H

#include <stdbool.h>
#include <stdint.h>

/** @brief Frame time of one scan code byte in ns (11 bits at 19200 baud, rounded up). */
#define RL_PC98_KBD_FRAME_NS 572917ull
/** @brief Bytes the queue holds. */
#define RL_PC98_KBD_QUEUE 16u

/** @brief What the keyboard drives; any callback may be NULL. */
typedef struct rl_pc98_kbd_bus {
    void *user;
    /** @brief The receive-ready output (IRQ1) changes level at ns. */
    void (*irq)(void *user, bool level, uint64_t ns);
} rl_pc98_kbd_bus;

/** @brief The device; everything a save state holds except the bus. */
typedef struct rl_pc98_kbd {
    uint8_t mode, command, status, data, last_tx;
    bool rx_ready, expect_mode;
    uint8_t queue[RL_PC98_KBD_QUEUE];
    unsigned head, count;
    uint8_t held[16];
    /** @brief When the byte at the head of the queue arrives, valid while a byte waits and none is ready. */
    uint64_t arrive_ns;
    bool transmitting;
    rl_pc98_kbd_bus bus;
} rl_pc98_kbd;

/** @brief Power on: mode byte expected, nothing held. */
void rl_pc98_kbd_reset(rl_pc98_kbd *k, const rl_pc98_kbd_bus *bus);
/** @brief The host presses (down) or releases a key with scan code 0-7Fh at ns. */
void rl_pc98_kbd_key(rl_pc98_kbd *k, uint8_t code, bool down, uint64_t ns);
/** @brief Delivers every byte due by ns. */
void rl_pc98_kbd_run(rl_pc98_kbd *k, uint64_t ns);
/** @brief Handles a read of port 41h or 43h; false when it is not the keyboard's. */
bool rl_pc98_kbd_read(rl_pc98_kbd *k, uint16_t port, uint64_t ns, uint8_t *value);
/** @brief Handles a write of port 41h or 43h; false when it is not the keyboard's. */
bool rl_pc98_kbd_write(rl_pc98_kbd *k, uint16_t port, uint8_t v, uint64_t ns);
/** @brief When the next byte becomes readable, or UINT64_MAX. */
uint64_t rl_pc98_kbd_next_event(const rl_pc98_kbd *k);

#endif
