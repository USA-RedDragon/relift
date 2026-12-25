/**
 * @file cia.h
 * @brief MOS 6526, 6526A (also the 8521) and 8520 Complex Interface Adapters.
 * A C port of MAME's mos6526 (src/devices/machine/mos6526.cpp, Curt Coder,
 * BSD-3-Clause, see NOTICE): the same cycle-exact timer A and B pipelines
 * (count, load and one-shot stages), the same interrupt control register with
 * its per-model quirks (an ICR read losing a timer B flag and sticky read
 * bits, the IRQ one cycle early, a timer-high write starting a one-shot, the
 * 8520's delayed interrupt sources), the BCD time-of-day clock with its
 * 50/60 Hz divider and alarm (6526) against the 8520's binary counter, the
 * serial shift register in both directions on SP and CNT, ports A and B with
 * their data direction registers, the PB6 and PB7 timer outputs (toggle and
 * pulse), the /PC handshake, the FLAG input and the /IRQ line. The 8520 is
 * complete so the Amiga can reuse it.
 *
 * Not ported: MAME's device framework (device_t, devcb, save_item state
 * saving, the emu_timer that pulses the TOD pin and the execute interface's
 * icount); the board pulses TOD itself (rl_cia_tod_w, rl_cia_tod_pulse) and
 * the whole state is the plain struct below, so a board saves it by copying.
 *
 * Time is the board's clock cycle (phi2), a monotonic uint64_t. Every
 * register access, pin write and rl_cia_next_event must be preceded by
 * rl_cia_run(cia, cycle), which steps the chip one phi2 cycle at a time
 * (skipping stretches in which nothing can change) until cia->cycle reaches
 * the given cycle; an access at cycle N is performed after N cycles of the
 * chip have completed and before the cycle N+1 does. Output pins are
 * reported through callbacks at the cycle of the step that changed them.
 * rl_cia_next_event bounds a run of lifted code: running to any cycle below
 * the value it returns changes neither the IRQ line nor any output pin.
 *
 * The board supplies the pin levels of ports A and B through the read
 * callbacks (the C64 keyboard matrix reads port B with port A driven), and
 * receives the driven levels through the write callbacks.
 */
#ifndef RELIFT_CHIPS_CIA_H
#define RELIFT_CHIPS_CIA_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    RL_CIA_6526,
    RL_CIA_6526A,
    RL_CIA_8521,
    RL_CIA_8520,
} rl_cia_model;

enum {
    RL_CIA_PRA = 0,
    RL_CIA_PRB = 1,
    RL_CIA_DDRA = 2,
    RL_CIA_DDRB = 3,
    RL_CIA_TA_LO = 4,
    RL_CIA_TA_HI = 5,
    RL_CIA_TB_LO = 6,
    RL_CIA_TB_HI = 7,
    RL_CIA_TOD_10THS = 8,
    RL_CIA_TOD_SEC = 9,
    RL_CIA_TOD_MIN = 10,
    RL_CIA_TOD_HR = 11,
    RL_CIA_SDR = 12,
    RL_CIA_ICR = 13,
    RL_CIA_IMR = 13,
    RL_CIA_CRA = 14,
    RL_CIA_CRB = 15,
};

/**
 * Pin callbacks, any of which may be NULL. A line callback receives the
 * level of the pin (for /IRQ, true is asserted, the pin low) and the chip
 * cycle at which it changed; a port write receives the value driven on the
 * pins (output bits from the port register, input bits high, PB6 and PB7
 * from the timers when enabled). A read callback returns the pin levels
 * (0xff when NULL). No callback may call back into the chip.
 */
typedef struct {
    void *user;
    void (*irq)(void *user, uint64_t cycle, bool asserted);
    void (*pc)(void *user, uint64_t cycle, bool level);
    void (*cnt)(void *user, uint64_t cycle, bool level);
    void (*sp)(void *user, uint64_t cycle, bool level);
    void (*pa_write)(void *user, uint64_t cycle, uint8_t value);
    void (*pb_write)(void *user, uint64_t cycle, uint8_t value);
    uint8_t (*pa_read)(void *user);
    uint8_t (*pb_read)(void *user);
} rl_cia_pins;

/** A chip. Plain state: copy it to save it. Fields are private to cia.c. */
typedef struct {
    rl_cia_pins pins;
    uint64_t cycle;
    bool is_8520;
    bool icr_read_loses_tb;
    bool icr_read_sticky;
    bool irq_one_cycle_early;
    bool timer_hi_starts_oneshot;
    bool irq_sources_delayed;
    uint32_t tod_mask;
    uint32_t tod_reset_value;
    uint8_t cra_mask;

    bool irq;
    int ir_set_prev;
    int ir_set_prev2;
    int icr7;
    int ir_latch;
    uint8_t icr;
    uint8_t imr;
    bool icr_read;
    bool icr_read_prev;
    bool ir_clr_pending;
    uint8_t icr_delay;
    uint8_t icr_new;
    uint8_t icr_sticky;
    uint8_t icr_sticky_next;

    int pc;
    int prb_access;
    uint8_t prb_rw;
    int flag;
    int flag_pending;
    uint8_t pra;
    uint8_t prb;
    uint8_t ddra;
    uint8_t ddrb;
    uint8_t pa;
    uint8_t pb;
    uint8_t pa_in;
    uint8_t pb_in;

    int sp;
    int cnt;
    uint8_t sdr;
    uint8_t shift;
    bool sdr_empty;
    bool shift_loaded;
    int bits;
    int sp_delay;
    int sdr_load_delay;
    uint8_t cnt_hist;
    bool sdr_force_finish;
    uint8_t sdr_recv;
    int sdr_recv_delay;

    int ta_out;
    int ta_out_last;
    int tb_out;
    int ta_pb6;
    int tb_pb7;
    int count_a0, count_a1, count_a2, count_a3;
    int feed_a0;
    int load_a0, load_a1, load_a2;
    int oneshot_a0;
    int count_b0, count_b1, count_b2, count_b3;
    int feed_b0;
    int load_b0, load_b1, load_b2;
    int oneshot_b0;
    uint16_t ta;
    uint16_t tb;
    uint16_t ta_latch;
    uint16_t tb_latch;
    uint8_t cra;
    uint8_t crb;

    int tod_in;
    int tod_pending;
    int tod_div;
    int alarm_pending;
    int tod_count;
    uint32_t tod;
    uint32_t tod_latch;
    uint32_t alarm;
    bool tod_stopped;
    bool tod_latched;
    bool alarm_match;
} rl_cia;

/** Set a chip up as a model with its pin callbacks (copied) and reset it at the given cycle. */
void rl_cia_init(rl_cia *cia, rl_cia_model model, const rl_cia_pins *pins, uint64_t cycle);
/** Hardware reset at the given cycle; the pin callbacks report the idle levels. */
void rl_cia_reset(rl_cia *cia, uint64_t cycle);
/** Run the chip up to the given cycle (a no-op when it is already there or past it). */
void rl_cia_run(rl_cia *cia, uint64_t cycle);
/** First cycle at which the IRQ line or an output pin may change; UINT64_MAX when never (until the next access or pin write). */
uint64_t rl_cia_next_event(const rl_cia *cia);

/** Register read with its side effects (latches, flag clears); run first. */
uint8_t rl_cia_read(rl_cia *cia, unsigned reg);
/** Register read without side effects, the debugger's view: ports and the time of day read 0xff. */
uint8_t rl_cia_peek(const rl_cia *cia, unsigned reg);
/** Register write; run first. */
void rl_cia_write(rl_cia *cia, unsigned reg, uint8_t value);

/** Drive the SP input pin (ignored while the serial port is in output mode). */
void rl_cia_sp_w(rl_cia *cia, int level);
/** Drive the CNT pin from outside (ignored in output mode); a rising edge shifts SP in and may count timers. */
void rl_cia_cnt_w(rl_cia *cia, int level);
/** Drive the /FLAG pin; a falling edge sets the FLAG interrupt. */
void rl_cia_flag_w(rl_cia *cia, int level);
/** Drive the TOD pin; a rising edge counts the time of day. */
void rl_cia_tod_w(rl_cia *cia, int level);
/** One full TOD pin pulse (high then low), the way the board's mains-frequency timer drives it. */
void rl_cia_tod_pulse(rl_cia *cia);

/** The level of the SP pin as the chip drives or last saw it. */
int rl_cia_sp_r(const rl_cia *cia);
/** The level of the CNT pin. */
int rl_cia_cnt_r(const rl_cia *cia);
/** True while /IRQ is asserted. */
bool rl_cia_irq_r(const rl_cia *cia);
/** The value driven on port A. */
uint8_t rl_cia_pa_r(const rl_cia *cia);
/** The value driven on port B, including PB6 and PB7 from the timers. */
uint8_t rl_cia_pb_r(const rl_cia *cia);

#endif
