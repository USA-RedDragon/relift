/**
 * @file apu.h
 * @brief The 2A03's sound unit: two pulse channels, the triangle, the noise
 * channel and the DMC, the frame counter with its IRQ, and the console's
 * nonlinear mixer.
 *
 * Time is in CPU cycles counted from power. The unit makes one sample per
 * cycle. A register write or a status read at cycle t first runs the unit
 * through t cycles, so the write is seen by cycle t + 1 and later ones, as on
 * the console where the CPU writes before the unit's clock of that cycle. The
 * caller gives each sample to a sink (the resampler); with no sink the
 * samples are dropped.
 *
 * The DMC reads sample bytes from CPU memory by stealing CPU cycles. The unit
 * only says when it wants a byte (rl_nes_apu_dmc_dma_pending) and where from;
 * the machine services the request at its next CPU read, with
 * rl_nes_apu_dmc_dma when no sprite DMA is running. The Dendy uses the NTSC
 * tables, as ares does.
 *
 * Everything except the sink pointer is plain data, so a save state is a
 * copy of the structure.
 */
#ifndef RELIFT_NES_APU_H
#define RELIFT_NES_APU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Which console: selects the period tables. */
typedef enum rl_nes_apu_region { RL_NES_APU_NTSC = 0, RL_NES_APU_PAL = 1, RL_NES_APU_DENDY = 2 } rl_nes_apu_region;

/** @brief One CPU cycle of output. */
typedef struct rl_nes_apu_sample {
    /** @brief The two pulse channels' summed 4-bit outputs. */
    uint8_t pulse;
    uint8_t triangle;
    uint8_t noise;
    /** @brief The DMC's 7-bit DAC level. */
    uint8_t dmc;
    /** @brief The mixed output, 0 to 32767. */
    int16_t mix;
} rl_nes_apu_sample;

/** @brief Receives each sample as the unit makes it. */
typedef void (*rl_nes_apu_sink_fn)(void *ctx, const rl_nes_apu_sample *sample);

/** @brief Supplies the byte at a CPU address for a DMC fetch. */
typedef uint8_t (*rl_nes_apu_fetch_fn)(void *ctx, uint16_t address);

/** @brief The length counter every channel but the DMC has. */
typedef struct rl_nes_apu_length {
    uint8_t counter, halt, enable, delay_halt, new_halt, delay_counter, counter_index;
} rl_nes_apu_length;

/** @brief The volume envelope. */
typedef struct rl_nes_apu_envelope {
    uint8_t speed, use_speed_as_volume, loop_mode, reload_decay, decay_counter, decay_volume;
} rl_nes_apu_envelope;

/** @brief The pulse sweep unit. */
typedef struct rl_nes_apu_sweep {
    uint8_t shift, decrement, period, counter, enable, reload;
    uint16_t pulse_period;
} rl_nes_apu_sweep;

/** @brief A pulse channel. */
typedef struct rl_nes_apu_pulse {
    rl_nes_apu_length length;
    rl_nes_apu_envelope envelope;
    rl_nes_apu_sweep sweep;
    uint16_t period_counter;
    uint8_t duty, duty_counter;
} rl_nes_apu_pulse;

/** @brief The triangle channel. */
typedef struct rl_nes_apu_triangle {
    rl_nes_apu_length length;
    uint16_t period_counter;
    uint8_t linear_length;
    uint16_t period;
    uint8_t step_counter, linear_length_counter, reload_linear;
} rl_nes_apu_triangle;

/** @brief The noise channel. */
typedef struct rl_nes_apu_noise {
    rl_nes_apu_length length;
    rl_nes_apu_envelope envelope;
    uint16_t period_counter;
    uint8_t period, short_mode;
    uint16_t lfsr;
} rl_nes_apu_noise;

/** @brief The delta modulation channel. */
typedef struct rl_nes_apu_dmc {
    uint16_t length_counter, period_counter;
    uint8_t irq_pending, period, irq_enable, loop_mode, dac_latch, address_latch, length_latch;
    uint16_t read_address;
    uint8_t bit_counter, dma_buffer_valid, dma_buffer, sample_valid, sample, dma_delay_counter;
} rl_nes_apu_dmc;

/** @brief The frame counter. */
typedef struct rl_nes_apu_frame {
    uint8_t irq_inhibit, mode, irq_pending, step;
    uint16_t counter;
    uint8_t odd, delay_irq, delay_counter[2];
} rl_nes_apu_frame;

/** @brief The unit's state. */
typedef struct rl_nes_apu {
    rl_nes_apu_pulse pulse[2];
    rl_nes_apu_triangle triangle;
    rl_nes_apu_noise noise;
    rl_nes_apu_dmc dmc;
    rl_nes_apu_frame frame;
    /** @brief The IRQ line as the unit last drove it (it is refreshed at set points, as on the console). */
    uint8_t irq_line;
    /** @brief The DMC wants a byte; cleared by rl_nes_apu_dmc_dma_fill. */
    uint8_t dmc_dma_pending;
    /** @brief The DMC's DMA has had its alignment cycle; a new request clears it. */
    uint8_t dmc_dma_dummy_read;
    uint8_t pal;
    /** @brief CPU cycles run since power. */
    uint64_t cycle;
    rl_nes_apu_sink_fn sink;
    void *sink_ctx;
} rl_nes_apu;

/** @brief Powers the unit on for region (every register and counter cleared). */
void rl_nes_apu_init(rl_nes_apu *a, rl_nes_apu_region region);
/** @brief Resets the unit as the console's reset button does: the triangle keeps its length counter. */
void rl_nes_apu_reset(rl_nes_apu *a);
/** @brief Sets where samples go (NULL drops them). */
void rl_nes_apu_set_sink(rl_nes_apu *a, rl_nes_apu_sink_fn sink, void *ctx);
/** @brief Runs the unit through cpu_cycle CPU cycles since power; a cycle already run does nothing. */
void rl_nes_apu_run_to(rl_nes_apu *a, uint64_t cpu_cycle);
/** @brief Writes register 0x4000 to 0x4013 or 0x4015 or 0x4017 at cpu_cycle; other addresses do nothing. */
void rl_nes_apu_write(rl_nes_apu *a, uint16_t address, uint8_t value, uint64_t cpu_cycle);
/**
 * @brief Reads 0x4015 at cpu_cycle. Bit 5 comes from open_bus. The frame IRQ
 * flag reads as it is and is cleared by the next even cycle.
 */
uint8_t rl_nes_apu_read_status(rl_nes_apu *a, uint8_t open_bus, uint64_t cpu_cycle);
/** @brief The level of the unit's IRQ line (frame counter or DMC). */
bool rl_nes_apu_irq_pending(const rl_nes_apu *a);
/** @brief The DMC has asked for a byte and the machine has not supplied it. */
bool rl_nes_apu_dmc_dma_pending(const rl_nes_apu *a);
/** @brief The CPU address of the byte the DMC wants, 0x8000 to 0xFFFF. */
uint16_t rl_nes_apu_dmc_dma_address(const rl_nes_apu *a);
/** @brief Gives the DMC the byte it asked for and ends the request. */
void rl_nes_apu_dmc_dma_fill(rl_nes_apu *a, uint8_t value);
/**
 * @brief Services the pending DMC request, for a CPU read at cpu_cycle with
 * no sprite DMA running (the unit is run to cpu_cycle first). The CPU halts,
 * the DMA aligns to a get cycle and reads through fetch; the unit runs
 * through every stolen cycle. Returns the CPU cycles stolen (3 or 4, more
 * when the unit asks again meanwhile), 0 when nothing was pending.
 */
uint32_t rl_nes_apu_dmc_dma(rl_nes_apu *a, uint64_t cpu_cycle, rl_nes_apu_fetch_fn fetch, void *ctx);

#endif
