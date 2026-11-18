/**
 * @file rbo.h
 * @brief The C ABI of the rustyboi oracle (src/lib.rs): one rustyboi
 * machine for the device checks of relift's Game Boy runtime. Hand-written
 * to match src/lib.rs. Test programs link it; relift never does.
 */
#ifndef RELIFT_GB_ORACLE_RBO_H
#define RELIFT_GB_ORACLE_RBO_H

#include <stddef.h>
#include <stdint.h>

/** @brief One machine; opaque. */
typedef struct rbo rbo;

/** @brief The CPU registers. */
typedef struct rbo_regs {
    uint8_t a, f, b, c, d, e, h, l;
    uint16_t pc, sp;
    uint8_t ime;
} rbo_regs;

/** @brief The device state rbo_state reports. */
typedef struct rbo_state_t {
    /** @brief The CPU's position and the resolved master cc. */
    uint64_t now, master_cc;
    /** @brief The timer's 16-bit internal counter (DIV is its high byte). */
    uint16_t div_counter;
    /** @brief Instructions left until a pending EI takes effect. */
    uint8_t ime_delay;
    uint8_t double_speed;
    uint32_t rom_bank, rom_bank0;
    /** @brief 0xFF00-0xFFFF as a host read sees them. */
    uint8_t io[256];
    /** @brief 0xC000-0xDFFF with the current bank. */
    uint8_t wram[0x2000];
    uint8_t vram[2][0x2000];
    uint8_t oam[0xA0];
    /** @brief Colour palette RAM pairs, palette * 4 + colour. */
    uint16_t bg_palette[32], obj_palette[32];
} rbo_state_t;

/** @brief Creates a machine in the post-boot state (model codes and flags of rlgbd_new_with); NULL if rom is not a cartridge. */
rbo *rbo_new(uint32_t model, const uint8_t *rom, size_t len, uint32_t flags);
void rbo_free(rbo *h);
/** @brief The instruction boundary: the opcode (fetch charged), or -1 when the boundary used the step. */
int32_t rbo_begin(rbo *h);
uint8_t rbo_read(rbo *h, uint16_t addr);
void rbo_write(rbo *h, uint16_t addr, uint8_t value);
void rbo_internal(rbo *h);
void rbo_idu(rbo *h, uint16_t pre);
/** @brief Ends a body of total dots, fetch included. */
void rbo_end(rbo *h, uint32_t total);
/** @brief Runs a control instruction; its dots, or -1 for another opcode. */
int32_t rbo_control(rbo *h, uint8_t op);
uint8_t rbo_dma_conflict(rbo *h, uint16_t addr);
uint32_t rbo_exec_native(rbo *h, uint8_t op);
uint32_t rbo_exec_native_cb(rbo *h, uint8_t cb);
/** @brief One whole instruction on rustyboi's CPU. */
uint32_t rbo_step_native(rbo *h);
void rbo_advance(rbo *h, uint64_t dots);
uint64_t rbo_now(rbo *h);
void rbo_get_regs(rbo *h, rbo_regs *out);
void rbo_set_regs(rbo *h, const rbo_regs *in);
void rbo_set_ime(rbo *h, uint8_t on);
uint8_t rbo_peek(rbo *h, uint16_t addr);
void rbo_state(rbo *h, rbo_state_t *out);
uint64_t rbo_present_hash(rbo *h);
uint32_t rbo_frame_poll(rbo *h);
const uint8_t *rbo_frame_rgb(rbo *h);
void rbo_set_buttons(rbo *h, uint8_t mask);
void rbo_audio_enable(rbo *h, uint8_t on);
size_t rbo_audio_take(rbo *h, float *out, size_t cap);

#endif
