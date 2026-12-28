/**
 * @file cdd.h
 * @brief The Sega CD's drive, a 4-bit MCU the sub CPU talks to through the
 * gate array: the ten status nibbles at $FF8038-$FF8041, the ten command
 * nibbles at $FF8042-$FF804B (the write to $FF804B processes the command),
 * the host clock enable (HOCK) at $FF8036, and the level 4 interrupt raised
 * at 75 Hz while HOCK is set and a status report is pending. Playing a data
 * track feeds each sector to the CD controller; playing an audio track
 * feeds 44.1 kHz frames to the CD-DA DAC.
 *
 * Ported from ares (md/mcd/cdd.cpp, io-internal.cpp, mcd.hpp, and the
 * session and MSF arithmetic of nall/cd/session.hpp). It carries this
 * notice:
 *
 * Copyright (c) 2004-2025 ares team, Near et al
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Time is in sub CPU clocks (12.5 MHz): the drive ticks every 384 * 434
 * clocks (75.004 Hz) and the DAC takes one frame every 12500000 / 44100
 * clocks, counted exactly. The supplied table of contents defines the session
 * (lead-in from -7350 to -151, track 1's pregap from -150, each track up to the
 * next one's start, lead-out of 6750 sectors). A sector's P–W symbols come
 * from the disc when present, or its P and Q channels follow the CD format
 * in ECMA-130 and IEC 60908. The ring and IRQ follow ares md/mcd/cdd.cpp
 * and io-internal.cpp at 0b928930af4cc59ed99e942996f0d3c815379388.
 * Seek latency, the Idle fix-up and the checksum are as
 * in ares. Where ares reports a command error, this drive also handles
 * fast forward and rewind (Scanning, SEGACD_CDD_SCAN_STEP sectors per tick
 * until Play or Pause) and the tray (DoorOpen reports TrayMoving for one
 * tick and then DoorOpened; DoorClose reports TrayMoving for one tick and
 * then reads the table of contents again).
 */
#ifndef RELIFT_SEGACD_CDD_H
#define RELIFT_SEGACD_CDD_H

#include <stdbool.h>
#include <stdint.h>

#include "cdc.h"
#include "cdda.h"

/** @brief Sub CPU clocks per drive divider count. */
#define SEGACD_CDD_DIVIDER 384u
/** @brief Divider counts per drive tick. */
#define SEGACD_CDD_COUNTER 434u
/** @brief Sub CPU clocks per drive tick (75 Hz). */
#define SEGACD_CDD_TICK (SEGACD_CDD_DIVIDER * SEGACD_CDD_COUNTER)
/** @brief The sub CPU clock in Hz. */
#define SEGACD_SUB_HZ 12500000u
/** @brief Sectors moved per tick while scanning. */
#define SEGACD_CDD_SCAN_STEP 30
/** @brief Sectors in the lead-in, as ares counts them. */
#define SEGACD_CDD_LEAD_IN 7500
/** @brief Track 1's pregap. */
#define SEGACD_CDD_PREGAP 150
/** @brief Sectors in the lead-out. */
#define SEGACD_CDD_LEAD_OUT 6750
/** @brief The most tracks a disc holds. */
#define SEGACD_CDD_TRACKS 99u

/** @brief Drive status codes, status nibble 0. */
enum {
    SEGACD_CDD_STOPPED = 0x0,
    SEGACD_CDD_PLAYING = 0x1,
    SEGACD_CDD_SEEKING = 0x2,
    SEGACD_CDD_SCANNING = 0x3,
    SEGACD_CDD_PAUSED = 0x4,
    SEGACD_CDD_DOOR_OPENED = 0x5,
    SEGACD_CDD_CHECKSUM_ERROR = 0x6,
    SEGACD_CDD_COMMAND_ERROR = 0x7,
    SEGACD_CDD_FUNCTION_ERROR = 0x8,
    SEGACD_CDD_READING_TOC = 0x9,
    SEGACD_CDD_TRACKING = 0xA,
    SEGACD_CDD_NO_DISC = 0xB,
    SEGACD_CDD_LEAD_OUT_AREA = 0xC,
    SEGACD_CDD_LEAD_IN_AREA = 0xD,
    SEGACD_CDD_TRAY_MOVING = 0xE,
    SEGACD_CDD_TEST = 0xF,
};

/** @brief Drive commands, command nibble 0. */
enum {
    SEGACD_CDD_CMD_IDLE = 0x0,
    SEGACD_CDD_CMD_STOP = 0x1,
    SEGACD_CDD_CMD_REQUEST = 0x2,
    SEGACD_CDD_CMD_SEEK_PLAY = 0x3,
    SEGACD_CDD_CMD_SEEK_PAUSE = 0x4,
    SEGACD_CDD_CMD_PAUSE = 0x6,
    SEGACD_CDD_CMD_PLAY = 0x7,
    SEGACD_CDD_CMD_FORWARD = 0x8,
    SEGACD_CDD_CMD_REVERSE = 0x9,
    SEGACD_CDD_CMD_TRACK_SKIP = 0xA,
    SEGACD_CDD_CMD_TRACK_CUE = 0xB,
    SEGACD_CDD_CMD_DOOR_CLOSE = 0xC,
    SEGACD_CDD_CMD_DOOR_OPEN = 0xD,
};

/** @brief Request reports, command nibble 3 of a Request. */
enum {
    SEGACD_CDD_REQ_ABSOLUTE = 0x0,
    SEGACD_CDD_REQ_RELATIVE = 0x1,
    SEGACD_CDD_REQ_TRACK = 0x2,
    SEGACD_CDD_REQ_LENGTH = 0x3,
    SEGACD_CDD_REQ_TRACKS = 0x4,
    SEGACD_CDD_REQ_TRACK_START = 0x5,
    SEGACD_CDD_REQ_ERROR = 0x6,
};

/** @brief Track types in a table of contents. */
enum {
    SEGACD_TRACK_AUDIO = 0,
    SEGACD_TRACK_DATA = 1,
};

/** @brief A disc's table of contents; track[i] is track i + 1. */
typedef struct segacd_toc {
    /** @brief Tracks on the disc, 1-99. */
    uint8_t count;
    struct {
        /** @brief The LBA of index 1, ascending; track 1 starts at 0. */
        int32_t lba;
        /** @brief SEGACD_TRACK_AUDIO or SEGACD_TRACK_DATA. */
        uint8_t type;
    } track[SEGACD_CDD_TRACKS];
    /** @brief The LBA of the lead-out. */
    int32_t lead_out;
} segacd_toc;

/** @brief A disc of decrypted 2352-byte sectors. */
typedef struct segacd_disc_ops {
    /** @brief Passed to every callback. */
    void *user;
    /** @brief Fills out with the table of contents; false when there is no disc. */
    bool (*toc)(void *user, segacd_toc *out);
    /** @brief Reads the 2352 raw bytes at lba into out; false when unreadable. */
    bool (*read_raw)(void *user, int32_t lba, uint8_t *out, bool *edc_verified);
    /** @brief Optional: reads 96 packed P–W symbols, P at bit 7, W at bit 0. */
    bool (*read_subcode)(void *user, int32_t lba, uint8_t *out);
} segacd_disc_ops;

/** @brief The drive's state. */
typedef struct segacd_cdd {
    /** @brief The disc, or user NULL and toc NULL for none. */
    segacd_disc_ops disc;
    /** @brief The decoded table of contents. */
    segacd_toc toc;
    /** @brief Whether a disc is in the tray. */
    bool loaded;
    /** @brief Whether the tray is open. */
    bool tray_open;
    /** @brief The CD controller fed by data tracks, or NULL. */
    segacd_cdc *cdc;
    /** @brief The DAC fed by audio tracks, or NULL. */
    segacd_cdda *dac;
    /** @brief The level 4 line; enable is $FF8032 bit 4. */
    segacd_irq_line irq;
    /** @brief Divider counts toward the next tick. */
    uint16_t counter;
    /** @brief The current status code. */
    uint8_t status_code;
    /** @brief The status to take when a seek or tray move ends. */
    uint8_t seeking;
    /** @brief Ticks left in the current seek. */
    uint16_t latency;
    /** @brief The current LBA. */
    int32_t sector;
    /** @brief The byte offset of the next audio frame in the sector. */
    uint16_t sample;
    /** @brief The current track, $A0 in the lead-in, $AA in the lead-out. */
    uint8_t track;
    /** @brief Whether the table of contents has been read. */
    bool toc_read;
    /** @brief Scan direction while Scanning: +1 forward, -1 reverse. */
    int8_t scan;
    /** @brief HOCK, $FF8036 bit 2. */
    bool host_clock;
    /** @brief A status report waits for the next tick's interrupt. */
    bool status_pending;
    /** @brief The status nibbles at $FF8038-$FF8041. */
    uint8_t status[10];
    /** @brief Sub-code ring and even byte address of the latest block. */
    uint16_t subcode[64];
    uint8_t subcode_address;
    /** @brief A block completed since the machine last checked IRQ6. */
    bool subcode_pending;
    /** @brief The command nibbles at $FF8042-$FF804B. */
    uint8_t command[10];
    /** @brief Sub clocks toward the next divider count. */
    uint32_t divider;
    /** @brief Sub clocks times 44100 toward the next DAC frame. */
    uint64_t pcm;
    /** @brief The sector held in raw, or INT32_MIN for none. */
    int32_t raw_lba;
    bool edc_verified;
    /** @brief The last sector read for audio. */
    uint8_t raw[SEGACD_SECTOR];
    /** @brief Ticks run (for tests and traces). */
    uint64_t ticks;
} segacd_cdd;

/** @brief Powers the drive on with disc (NULL for none); keeps cdc and dac. */
void segacd_cdd_reset(segacd_cdd *d, const segacd_disc_ops *disc);
/** @brief Puts a disc in the tray and starts reading its table of contents. */
void segacd_cdd_insert(segacd_cdd *d, const segacd_disc_ops *disc);
/** @brief Takes the disc out. */
void segacd_cdd_eject(segacd_cdd *d);
/** @brief Runs one 75 Hz drive tick. */
void segacd_cdd_tick(segacd_cdd *d);
/** @brief Produces one 44.1 kHz DAC frame. */
void segacd_cdd_sample(segacd_cdd *d);
/** @brief Runs the drive and the DAC for this many sub CPU clocks. */
void segacd_cdd_step(segacd_cdd *d, uint32_t clocks);
/** @brief Processes the command nibbles into a status report. */
void segacd_cdd_process(segacd_cdd *d);
/** @brief Whether the ten nibbles' checksum (nibble 9) holds. */
bool segacd_cdd_checksum_ok(const uint8_t nibbles[10]);
/** @brief Sets nibble 9 to the checksum of nibbles 0-8. */
void segacd_cdd_checksum(uint8_t nibbles[10]);
/** @brief Whether track (1-99) is a data track. */
bool segacd_cdd_track_is_data(const segacd_cdd *d, uint8_t track);
/** @brief The track holding lba (1-99), or 0. */
uint8_t segacd_cdd_track_at(const segacd_cdd *d, int32_t lba);
/** @brief Reads a sub CPU port $FF8036-$FF804B; addr is the low 9 address bits, even. */
uint16_t segacd_cdd_io_read(segacd_cdd *d, uint32_t addr);
/** @brief Writes a sub CPU port $FF8034-$FF804B; upper and lower select the bytes. */
void segacd_cdd_io_write(segacd_cdd *d, uint32_t addr, uint16_t value, bool upper, bool lower);

#endif
