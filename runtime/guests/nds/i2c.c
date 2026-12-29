/**
 * @file i2c.c
 * @brief The DSi's I2C bus on the ARM7 (I2C_DATA and I2C_CNT: start and stop conditions, the data direction, the ack
 * bit, the busy bit and the interrupt of IF2 bit 13), the two Aptina sensors on the shared bus and the BPTWL power
 * micro (device 4Ah): its register file with the version, the power button status and tapping modes, the battery, the
 * LEDs, the volume and backlight levels and the boot flags, and the power and volume buttons of the host's input.
 * Unpowered sensors and all other addresses do not acknowledge the address byte.
 *
 * Fresh C from GBATEK ("DSi I2C Bus", "DSi I2C Device 4Ah (BPTWL chip)", "DSi Power Button").
 */
#include "nds_int.h"

#include <string.h>

enum {
    BPTWL = 0x4A,
    CNT_STOP = 0x01,
    CNT_START = 0x02,
    CNT_ERROR = 0x04,
    CNT_ACK = 0x10,
    CNT_READ = 0x20,
    CNT_IRQ = 0x40,
    CNT_BUSY = 0x80,
    CNT_BITS = 0x77,
    BIT_TICKS = 168,
    BYTE_TICKS = 9 * BIT_TICKS,
    TAP_IRQ = 0x01,
    REG_POWER = 0x10,
    REG_VOLUME = 0x40,
    REG_BACKLIGHT = 0x41,
    REG_HOLD = 0x81,
};

/**
 * @brief The BPTWL's registers after power-on. The values GBATEK gives: version 33h, 5Ah in reserved registers, the
 * tap and hold delays 10h and 64h, the battery calibration reading as not done (E0h, 50h). The rest are relift's: a
 * battery that reads full and not charging (0Fh), the sleep register's 07h ("normal"), both power button modes off
 * (auto-reset), the LEDs off, volume 0Fh and backlight 02h.
 */
void nds_i2c_reset(rl_nds *m)
{
    nds_i2c *c = &m->dd.i2c;
    rl_event ev = c->ev, hold = c->hold, watchdog = c->watchdog;
    memset(c, 0, sizeof *c);
    c->ev = ev;
    c->hold = hold;
    c->watchdog = watchdog;
    c->end = NDS_NEVER;
    memset(c->reg, 0x5A, sizeof c->reg);
    static const uint8_t zero[] = {0x01, 0x10, 0x11, 0x12, 0x30, 0x31, 0x60, 0x63, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76};
    for (unsigned i = 0; i < sizeof zero; i++)
        c->reg[zero[i]] = 0;
    c->reg[0x00] = 0x33;
    c->reg[0x02] = 0x50;
    c->reg[0x20] = 0x0F;
    c->reg[0x21] = 0x07;
    c->reg[REG_VOLUME] = 0x0F;
    c->reg[REG_BACKLIGHT] = 0x02;
    c->reg[0x61] = 0xE0;
    c->reg[0x62] = 0x50;
    c->reg[0x80] = 0x10;
    c->reg[REG_HOLD] = 0x64;
}

static void settle(rl_nds *m, uint64_t t);
static void hold_fire(rl_sched *s, rl_event *e, uint64_t when);

static void byte_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_nds *m = e->opaque;
    if (m->dd.i2c.end != NDS_NEVER && when >= m->dd.i2c.end)
        settle(m, when);
}

static void watchdog_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_nds *m = e->opaque;
    if (!m->dd.i2c.reset_req)
        nds_spi_power_off(m, when);
}

void nds_i2c_attach(rl_nds *m)
{
    m->dd.i2c.watchdog = (rl_event){.fire = watchdog_fire, .opaque = m};
    m->dd.i2c.ev = (rl_event){.fire = byte_fire, .opaque = m};
    m->dd.i2c.hold = (rl_event){.fire = hold_fire, .opaque = m};
}

/** @brief Ends the byte in flight: I2C_DATA and the ack show, the busy bit clears, the interrupt rises. */
static void settle(rl_nds *m, uint64_t t)
{
    nds_i2c *c = &m->dd.i2c;
    uint64_t end = c->end;
    c->end = NDS_NEVER;
    c->data = c->out;
    if (!(c->cnt & CNT_READ))
        c->cnt = (uint8_t)((c->cnt & ~CNT_ACK) | (c->ack ? CNT_ACK : 0));
    if (c->cnt & CNT_IRQ)
        nds_irq2_set(m, NDS_IE2_I2C, end < t ? end : t);
}

/**
 * @brief A read of BPTWL register r. Reserved registers read 5Ah. The power button status clears its bits 0 and 3
 * (the press and the hold events) once read.
 */
static uint8_t bp_read(nds_i2c *c, uint8_t r)
{
    uint8_t v = c->reg[r];
    if (r == REG_POWER)
        c->reg[r] &= (uint8_t)~0x09u;
    return v;
}

/** @brief A write of BPTWL register r: only the registers GBATEK lists as read and write take it, the levels cropped. */
static void bp_write(nds_i2c *c, uint8_t r, uint8_t v)
{
    switch (r) {
    case 0x11:
    case 0x12:
    case 0x21:
    case 0x30:
    case 0x31:
    case 0x60:
    case 0x63:
    case 0x80:
    case REG_HOLD:
        c->reg[r] = v;
        if (r == 0x11 && v == 1)
            c->reg[0x11] = 0, c->reset_req = true;
        return;
    case REG_VOLUME:
        c->reg[r] = v > 0x1F ? 0x1F : v;
        return;
    case REG_BACKLIGHT:
        c->reg[r] = v > 4 ? 4 : v;
        return;
    case 0x70:
        c->reg[r] = v & 1;
        return;
    case 0x71:
        c->reg[r] = v & 2;
        return;
    default:
        if (r >= 0x72 && r <= 0x76)
            c->reg[r] = v;
        return;
    }
}

/**
 * @brief Runs the byte a write of I2C_CNT with the busy bit starts, at once, and leaves its result for the end of the
 * byte. With the error bit set only the start and stop conditions go out, no byte.
 */
static void begin(rl_nds *m, uint8_t cnt, uint64_t now)
{
    nds_i2c *c = &m->dd.i2c;
    c->out = c->data;
    c->ack = 1;
    if (!(cnt & CNT_ERROR)) {
        if (cnt & CNT_START) {
            c->started = true;
            c->present = nds_camera_select(m, c->data) || (c->data & 0xFEu) == BPTWL;
            c->indexed = false;
            c->ack = c->present;
        } else if (!c->started || !c->present) {
            c->ack = 0;
            c->out = 0xFF;
        } else if (m->dd.camera.device) {
            c->out = nds_camera_byte(m, (cnt & CNT_READ) != 0, c->data);
        } else if (cnt & CNT_READ) {
            c->out = bp_read(c, c->index++);
        } else if (!c->indexed) {
            c->index = c->data;
            c->indexed = true;
        } else {
            if (c->index == 0x30 && ((c->data ^ c->reg[0x30]) & 0x10))
                nds_sdio_reset(m);
            bp_write(c, c->index++, c->data);
        }
    }
    if (cnt & CNT_STOP) {
        c->started = false;
        c->present = false;
    }
    c->end = now + BYTE_TICKS;
    if (m->sched)
        rl_sched_post(m->sched, &c->ev, c->end);
}

uint32_t nds_i2c_read(rl_nds *m, uint64_t now)
{
    nds_i2c *c = &m->dd.i2c;
    if (c->end != NDS_NEVER && now >= c->end)
        settle(m, now);
    uint32_t cnt = c->cnt;
    if (c->end != NDS_NEVER)
        cnt |= CNT_BUSY;
    return (uint32_t)c->data | cnt << 8;
}

/**
 * coverage: nds/dsi i2c.bus.data i2c.bus.cnt.stop i2c.bus.cnt.start i2c.bus.cnt.error i2c.bus.cnt.ack i2c.bus.cnt.dir
 * coverage: nds/dsi i2c.bus.cnt.irq i2c.bus.cnt.busy i2c.bus.devices i2c.bptwl.version i2c.bptwl.status
 * coverage: nds/dsi i2c.bptwl.power i2c.bptwl.reset i2c.bptwl.irq i2c.bptwl.battery i2c.bptwl.sleep
 * coverage: nds/dsi i2c.bptwl.wifiled i2c.bptwl.camled i2c.bptwl.volume i2c.bptwl.backlight
 * coverage: nds/dsi i2c.bptwl.calibration i2c.bptwl.powerled i2c.bptwl.bootflag i2c.bptwl.tapdelay
 * coverage: nds/registers arm7:0x04004500 arm7:0x04004501
 */
void nds_i2c_write(rl_nds *m, uint32_t v, uint32_t mask, uint64_t now)
{
    nds_i2c *c = &m->dd.i2c;
    if (c->end != NDS_NEVER && now >= c->end)
        settle(m, now);
    if (c->end != NDS_NEVER)
        return;
    if (mask & 0xFF)
        c->data = (uint8_t)v;
    if (!(mask & 0xFF00))
        return;
    uint8_t cnt = (uint8_t)(v >> 8);
    if (!(cnt & (CNT_READ | CNT_BUSY)))
        cnt = (uint8_t)((cnt & ~CNT_ACK) | (c->cnt & CNT_ACK));
    c->cnt = cnt & CNT_BITS;
    if (cnt & CNT_BUSY)
        begin(m, cnt, now);
}

static void hold_fire(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    rl_nds *m = e->opaque;
    nds_i2c *c = &m->dd.i2c;
    if (!c->down)
        return;
    c->reg[REG_POWER] |= 0x08;
    nds_spi_power_off(m, when);
}

/**
 * @brief The power and volume buttons. A press of the power button sets the status bits 0 (pressed) and 1 (down) of
 * register 10h and, when register 12h bit 0 asks for interrupts, pulses the interrupt line; holding it for the hold
 * delay (register 81h, in units of 10 ms) sets bit 3 and powers the console off. The volume buttons step register 40h
 * by one and pulse the line as well.
 *
 * coverage: nds/dsi i2c.bptwl.shutdown i2c.bptwl.buttons
 */
void nds_i2c_buttons(rl_nds *m, const rl_nds_input *before, const rl_nds_input *now, uint64_t tick)
{
    nds_i2c *c = &m->dd.i2c;
    if (!m->dsi.on)
        return;
    bool irq = (c->reg[0x12] & TAP_IRQ) != 0;
    if (now->power != before->power) {
        c->down = now->power;
        if (now->power) {
            c->reg[REG_POWER] |= 0x03;
            if (irq) {
                nds_gpio_pulse_power(m, tick);
                if (m->sched)
                    rl_sched_post(m->sched, &c->watchdog, tick + 5ull * RL_NDS_TICK_HZ);
            }
            if (m->sched)
                rl_sched_post(m->sched, &c->hold, tick + (uint64_t)c->reg[REG_HOLD] * (RL_NDS_TICK_HZ / 100u));
        } else {
            if (!irq && !rl_nds_powered_off(m)) {
                c->reg[0x70] = 1;
                c->reset_req = true;
            }
            c->reg[REG_POWER] &= (uint8_t)~0x02u;
            if (m->sched)
                rl_sched_cancel(m->sched, &c->hold);
        }
    }
    if (now->vol_up && !before->vol_up) {
        if (c->reg[REG_VOLUME] < 0x1F)
            c->reg[REG_VOLUME]++;
        if (irq)
            nds_gpio_pulse_power(m, tick);
    }
    if (now->vol_down && !before->vol_down) {
        if (c->reg[REG_VOLUME] > 0)
            c->reg[REG_VOLUME]--;
        if (irq)
            nds_gpio_pulse_power(m, tick);
    }
}

bool rl_nds_dsi_reset_requested(const rl_nds *m) { return m->dd.i2c.reset_req; }
