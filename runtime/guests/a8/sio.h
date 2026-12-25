/**
 * @file sio.h
 * @brief The peripheral side of the Atari SIO bus, high level: disk drives
 * D1-D8 over in-memory sector images, and a cassette recorder playing
 * decoded records (Altirra Hardware Reference Manual, chapters 9 and 10;
 * facts only).
 *
 * The computer drives the bus as on the hardware: the PIA's CB2 output is
 * the command line, POKEY's serial output the data out line, and the PIA's
 * CA2 output the cassette motor line. A command frame is the bytes POKEY
 * shifts out while the command line is low; when the line rises, a drive
 * whose device id ($31-$38) and checksum match answers. Its reply bytes
 * (ACK $41, NAK $4E, Complete $43, Error $45, data frames with their carry
 * wrap-around checksum) are queued with the cycle their stop bit ends and
 * handed to POKEY with rl_pokey_receive when the machine catches up to it.
 *
 * Timing (machine cycles from microseconds at the region's clock): a reply
 * byte takes 510 us (ten bits at 51 us, a 1050's bit time) and the next
 * byte starts 549 us after the last one started (Table 50). The ACK starts
 * 400 us after the command line rises (the manual allows 0-16 ms), Complete
 * or Error 250 us after the ACK ends (the minimum dead time), and a read's
 * data frame follows Complete back to back. A write's data frame ACK
 * starts 850 us after its last byte. No seek or rotation time is modelled.
 *
 * Disk images are the caller's buffer: an ATR payload without its 16-byte
 * header, sectors in order, and for 256-byte sectors the first three
 * sectors stored as 128 bytes. Writes go to the buffer.
 *
 * The cassette plays records of bytes: after each record's leading gap of
 * motor-on time, its bytes arrive at the record's baud rate (ten bits per
 * byte) through rl_pokey_receive; time on the tape runs only while the
 * motor line is low.
 */
#ifndef RELIFT_A8_SIO_H
#define RELIFT_A8_SIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "antic.h"
#include "pokey.h"

/** @brief Reply bytes the queue holds (a double density sector reply needs 259). */
#define RL_A8_SIO_QUEUE 1024u
/** @brief Disk drives on the bus. */
#define RL_A8_SIO_DRIVES 8u

/** @brief SIO protocol bytes. */
enum rl_a8_sio_byte { RL_A8_SIO_ACK = 0x41, RL_A8_SIO_NAK = 0x4E, RL_A8_SIO_COMPLETE = 0x43, RL_A8_SIO_ERROR = 0x45 };

/** @brief A mounted disk. */
typedef struct rl_a8_disk {
    uint8_t *data;
    size_t size;
    uint16_t sector_size;
    uint32_t sectors;
    bool write_protect;
    bool mounted;
    /** @brief The four status bytes the last command left (drive status, inverted FDC status, timeout, unused). */
    uint8_t status[4];
} rl_a8_disk;

/** @brief A cassette record: a leading gap, then bytes at a baud rate. */
typedef struct rl_a8_tape_record {
    uint32_t gap_ms;
    uint32_t baud;
    uint32_t offset;
    uint32_t length;
} rl_a8_tape_record;

/** @brief The cassette: the records and the bytes they index. */
typedef struct rl_a8_tape {
    const uint8_t *bytes;
    const rl_a8_tape_record *records;
    size_t count;
    /** @brief The motor line is low. */
    bool motor;
    /** @brief The cycle the motor last started, and the tape time (cycles of motor time) then. */
    uint64_t motor_since;
    uint64_t base;
    /** @brief The record playing, the next byte in it, and the tape time its data starts. */
    size_t record;
    uint32_t index;
    uint64_t start;
} rl_a8_tape;

/** @brief The bus. */
typedef struct rl_a8_sio {
    rl_pokey *pokey;
    uint64_t clock_num, clock_den;
    rl_a8_disk disk[RL_A8_SIO_DRIVES];
    rl_a8_tape tape;
    uint64_t q_cycle[RL_A8_SIO_QUEUE];
    uint8_t q_byte[RL_A8_SIO_QUEUE];
    size_t q_head, q_len;
    bool command;
    uint8_t frame[5];
    unsigned frame_len;
    /** @brief A write data frame being received: drive, command, sector, bytes expected and received. */
    bool receiving;
    unsigned unit;
    uint8_t cmd;
    uint32_t sector;
    unsigned need, got;
    uint8_t buf[257];
    /** @brief The cycle the last queued reply byte started (the next starts 549 us later at the earliest). */
    uint64_t last_start;
    bool any_sent;
} rl_a8_sio;

/** @brief Empties the bus (no disks, no tape) for pokey at region's clock. */
void rl_a8_sio_reset(rl_a8_sio *s, rl_pokey *pokey, rl_atari_region region);
/** @brief The carry wrap-around checksum of n bytes. */
uint8_t rl_a8_sio_checksum(const uint8_t *data, size_t n);
/** @brief Machine cycles in us microseconds (rounded down). */
uint64_t rl_a8_sio_us(const rl_a8_sio *s, uint64_t us);
/**
 * @brief Mounts data (size bytes, sector_size 128 or 256) as drive unit
 * (1-8); false when the size is no whole number of sectors.
 */
bool rl_a8_sio_mount(rl_a8_sio *s, unsigned unit, uint8_t *data, size_t size, uint16_t sector_size, bool write_protect);
/** @brief Removes the drive: it no longer answers. */
void rl_a8_sio_unmount(rl_a8_sio *s, unsigned unit);
/** @brief The byte offset and length of sector (1-based) on d, false when out of range. */
bool rl_a8_disk_sector(const rl_a8_disk *d, uint32_t sector, size_t *offset, size_t *length);
/** @brief The command line (PIA CB2) is at level from cycle on. */
void rl_a8_sio_command_line(rl_a8_sio *s, bool level, uint64_t cycle);
/** @brief POKEY finished shifting byte out at cycle (its serial callback). */
void rl_a8_sio_serial_out(rl_a8_sio *s, uint8_t byte, uint64_t cycle);
/** @brief The motor line (PIA CA2) is at level from cycle on; low runs the tape. */
void rl_a8_sio_motor_line(rl_a8_sio *s, bool level, uint64_t cycle);
/** @brief Loads a tape at its start (records index bytes; both outlive the tape). */
void rl_a8_sio_tape_load(rl_a8_sio *s, const uint8_t *bytes, const rl_a8_tape_record *records, size_t count);
/**
 * @brief The OS's fast path (os.h): runs command cmd with aux on device (a
 * drive $31-$38, the cassette $60) at once, with no bytes on the serial
 * port, through the same drive model the bus uses: a read fills buf (len
 * bytes), a write takes them. Returns the SIO status the OS would report (1,
 * $8A timeout, $8B NAK, $8F checksum, $90 device error) and in *cycles the
 * time the exchange takes on the bus. The cassette reads its next record.
 */
uint8_t rl_a8_sio_direct(rl_a8_sio *s, uint8_t device, uint8_t cmd, uint16_t aux, uint8_t *buf, size_t len, bool write,
                         uint64_t *cycles);
/** @brief Hands POKEY every reply and tape byte due at or before cycle, in order. */
void rl_a8_sio_catch_up(rl_a8_sio *s, uint64_t cycle);
/** @brief The cycle the next byte reaches POKEY, or UINT64_MAX. */
uint64_t rl_a8_sio_next(const rl_a8_sio *s);

#endif
