/**
 * @file pic.h
 * @brief The two i8259A interrupt controllers of the PC-98 (master at ports
 * 00h/02h, slave at 08h/0Ah, the slave cascaded on master IR7), ported
 * from neetan's i8259a_pic.rs (BSD-3-Clause, see NOTICE-neetan) with
 * the OCW2 rotate commands, AEOI, poll mode and level-triggered inputs
 * of the i8259A data sheet added.
 *
 * Interrupt lines are numbered 0-7 for the master and 8-15 for the slave
 * (slave IRn is line 8+n; line 7 is taken by the cascade). A CPU
 * acknowledge returns the vector and moves the request to in-service.
 */
#ifndef RELIFT_PC98_PIC_H
#define RELIFT_PC98_PIC_H

#include <stdbool.h>
#include <stdint.h>

/** @brief One i8259A. */
typedef struct rl_pc98_pic_chip {
    uint8_t icw[4];
    uint8_t imr, isr, irr;
    uint8_t ocw3;
    /** @brief The line with the lowest priority is pry - 1; the highest is pry. */
    uint8_t pry;
    /** @brief Next ICW expected at the odd port (1-3), or 0 when initialised. */
    uint8_t write_icw;
    /** @brief Levels the outside drives on the request pins. */
    uint8_t lines;
    bool rotate_aeoi;
    bool poll;
} rl_pc98_pic_chip;

/** @brief Master and slave; everything a save state holds. */
typedef struct rl_pc98_pic {
    rl_pc98_pic_chip chip[2];
} rl_pc98_pic;

/** @brief What an interrupt acknowledge returned. */
typedef struct rl_pc98_pic_ack {
    /** @brief Line 0-15, or -1 for a spurious acknowledge. */
    int line;
    uint8_t vector;
} rl_pc98_pic_ack;

/** @brief Power on: both chips uninitialised, every line masked. */
void rl_pc98_pic_reset(rl_pc98_pic *p);
/**
 * @brief The state the PC-98 BIOS leaves after its init sequence: master
 * vectors 08h, slave 10h, cascade on IR7, master ICW4 1Dh (buffered, master,
 * AEOI off), slave ICW4 09h.
 */
void rl_pc98_pic_bios_defaults(rl_pc98_pic *p);
/** @brief A write to the even port (A0 = 0) of chip 0 (master) or 1 (slave): ICW1, OCW2 or OCW3. */
void rl_pc98_pic_write0(rl_pc98_pic *p, unsigned chip, uint8_t data);
/** @brief A write to the odd port (A0 = 1): ICW2-4 while initialising, else OCW1 (the mask). */
void rl_pc98_pic_write1(rl_pc98_pic *p, unsigned chip, uint8_t data);
/** @brief A read of the even port: IRR, ISR (OCW3), or the poll word after an OCW3 poll command. */
uint8_t rl_pc98_pic_read0(rl_pc98_pic *p, unsigned chip);
/** @brief A read of the odd port: the mask. */
uint8_t rl_pc98_pic_read1(const rl_pc98_pic *p, unsigned chip);
/** @brief Drives interrupt line (0-15) to level; edge mode latches a rise, level mode follows the line. */
void rl_pc98_pic_set_line(rl_pc98_pic *p, unsigned line, bool level);
/** @brief Latches a request on line (0-15) as a pulse. */
void rl_pc98_pic_raise(rl_pc98_pic *p, unsigned line);
/** @brief Clears a latched request on line (0-15). */
void rl_pc98_pic_clear(rl_pc98_pic *p, unsigned line);
/** @brief Whether the INT output of the master is asserted (an acknowledge would return a line). */
bool rl_pc98_pic_pending(const rl_pc98_pic *p);
/** @brief The CPU's interrupt acknowledge: the vector and the line (spurious when nothing is pending). */
rl_pc98_pic_ack rl_pc98_pic_acknowledge(rl_pc98_pic *p);

#endif
