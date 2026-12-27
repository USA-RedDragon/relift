/**
 * @file gpio.c
 * @brief The DSi's GPIO registers on the ARM7 (data in and out, direction, interrupt edge select and enable, and
 * GPIO_WIFI) with the edge interrupts into IF2 bits 0 to 7, and the console ID registers. Of the pins, the interrupt
 * line of the BPTWL (GPIO33[2], the power button pulse) is driven by i2c.c; the others read as GBATEK's normal state
 * (the headphone not connected).
 *
 * The console ID is not a real console's: relift answers a fixed value of its own, the ASCII bytes "RELIFT" in memory order followed
 * by two zero bytes, and a flag that says the ID is ready. Nothing that derives a key from an ID is implemented.
 *
 * Fresh C from GBATEK ("DSi GPIO Registers", "DSi Console IDs").
 */
#include "nds_int.h"

#include <string.h>

enum {
    PINS = 0xF7,
    EXT_NORMAL = 0xD7,
    WIFI_BITS = 0x0101,
    POWER_PIN = 6,
};

static const uint64_t synthetic_id = 0x00005446494C4552ull;

static uint8_t level(const nds_gpio *g) { return (uint8_t)(g->ext & (g->out | (uint8_t)~g->dir) & PINS); }

/** @brief Re-reads the pins and raises the IF2 bit of each enabled pin that changed to the edge selected. */
static void evaluate(rl_nds *m, uint64_t tick)
{
    nds_gpio *g = &m->dd.gpio;
    uint8_t now = level(g), diff = (uint8_t)(now ^ g->in);
    g->in = now;
    for (unsigned n = 0; n < 8; n++) {
        if (!(diff >> n & 1) || !(g->enable >> n & 1))
            continue;
        if (((g->edge >> n) & 1) == ((now >> n) & 1))
            nds_irq2_set(m, 1u << n, tick);
    }
}

void nds_gpio_reset(rl_nds *m)
{
    nds_gpio *g = &m->dd.gpio;
    uint64_t id = g->id ? g->id : synthetic_id;
    memset(g, 0, sizeof *g);
    g->id = id;
    g->ext = EXT_NORMAL;
    g->in = level(g);
}

void nds_gpio_ext(rl_nds *m, unsigned n, bool high, uint64_t tick)
{
    nds_gpio *g = &m->dd.gpio;
    g->ext = (uint8_t)((g->ext & ~(1u << n)) | ((unsigned)high << n));
    evaluate(m, tick);
}

void nds_gpio_pulse_power(rl_nds *m, uint64_t tick)
{
    nds_gpio_ext(m, POWER_PIN, false, tick);
    nds_gpio_ext(m, POWER_PIN, true, tick);
}

/**
 * coverage: nds/dsi gpio.datain gpio.dataout gpio.direction gpio.edge gpio.enable gpio.wifi gpio.headphone
 * coverage: nds/dsi gpio.powerbutton gpio.soundenable
 * coverage: nds/registers arm7:0x04004C00 arm7:0x04004C01 arm7:0x04004C02 arm7:0x04004C03 arm7:0x04004C04
 * coverage: nds/dsi consoleid.code consoleid.flag consoleid.disable
 * coverage: nds/registers arm7:0x04004D00 arm7:0x04004D08
 */
uint32_t nds_gpio_read(rl_nds *m, uint32_t off)
{
    const nds_gpio *g = &m->dd.gpio;
    switch (off) {
    case 0x4C00:
        return (uint32_t)g->in | (uint32_t)g->dir << 8 | (uint32_t)g->edge << 16 | (uint32_t)g->enable << 24;
    case 0x4C04:
        return g->wifi;
    case 0x4D00:
        return m->dsi.rom & NDS_ROM_NOID ? 0 : (uint32_t)g->id;
    case 0x4D04:
        return m->dsi.rom & NDS_ROM_NOID ? 0 : (uint32_t)(g->id >> 32);
    default:
        return 0;
    }
}

void nds_gpio_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    nds_gpio *g = &m->dd.gpio;
    if (off == 0x4C04) {
        g->wifi = (uint16_t)((g->wifi & ~mask) | (v & mask & WIFI_BITS));
        return;
    }
    if (off != 0x4C00)
        return;
    nds_snd_run(m, now);
    uint8_t *f[4] = {&g->out, &g->dir, &g->edge, &g->enable};
    for (unsigned i = 0; i < 4; i++)
        if (mask >> (8 * i) & 0xFF)
            *f[i] = (uint8_t)(v >> (8 * i) & PINS);
    evaluate(m, now);
}

void rl_nds_dsi_set_console_id(rl_nds *m, uint64_t id) { m->dd.gpio.id = id; }

bool nds_dsidev_has(uint32_t off)
{
    return off == 0x4500 || off == 0x4600 || off == 0x4604 || off == 0x4700 || off == 0x4C00 || off == 0x4C04 || off == 0x4D00 ||
           off == 0x4D04 || off == 0x4D08 || (off >= 0x4400 && off < 0x4500) || (off >= 0x4800 && off < 0x4C00);
}

uint32_t nds_dsidev_read(rl_nds *m, uint32_t off, uint64_t now, bool peek)
{
    uint32_t ext = m->dsi.ext7;
    if (off >= 0x4400 && off < 0x4500)
        return ext & NDS_EXT7_AES ? nds_aes_read(m, off, now, peek) : 0;
    if (off >= 0x4A00 && off < 0x4C00)
        return ext & (1u << 19) ? nds_sdio_read(m, off, peek, now) : 0;
    if (off >= 0x4800 && off < 0x4A00)
        return ext & NDS_EXT7_SDMMC ? nds_sdmmc_read(m, off, now, peek) : 0;
    switch (off) {
    case 0x4500:
        return ext & NDS_EXT7_I2C ? nds_i2c_read(m, now) : 0;
    case 0x4600:
    case 0x4604:
        return ext & NDS_EXT7_MIC ? nds_mic_read(m, off, peek) : 0;
    case 0x4700:
        return ext & NDS_EXT7_SNDEX ? nds_mic_read(m, off, peek) : 0;
    case 0x4C00:
    case 0x4C04:
        return ext & NDS_EXT7_GPIO ? nds_gpio_read(m, off) : 0;
    default:
        return nds_gpio_read(m, off);
    }
}

void nds_dsidev_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    uint32_t ext = m->dsi.ext7;
    if (off >= 0x4400 && off < 0x4500) {
        if (ext & NDS_EXT7_AES)
            nds_aes_write(m, off, v, mask, now);
        return;
    }
    if (off >= 0x4A00 && off < 0x4C00) {
        if (ext & (1u << 19))
            nds_sdio_write(m, off, v, mask, now);
        return;
    }
    if (off >= 0x4800 && off < 0x4A00) {
        if (ext & NDS_EXT7_SDMMC)
            nds_sdmmc_write(m, off, v, mask, now);
        return;
    }
    switch (off) {
    case 0x4500:
        if (ext & NDS_EXT7_I2C)
            nds_i2c_write(m, v, mask, now);
        return;
    case 0x4600:
        if (ext & NDS_EXT7_MIC)
            nds_mic_write(m, off, v, mask, now);
        return;
    case 0x4700:
        if (ext & NDS_EXT7_SNDEX)
            nds_mic_write(m, off, v, mask, now);
        return;
    case 0x4C00:
    case 0x4C04:
        if (ext & NDS_EXT7_GPIO)
            nds_gpio_write(m, off, v, mask, now);
        return;
    default:
        return;
    }
}

void nds_dsidev_reset(rl_nds *m)
{
    nds_camera_reset(m);
    nds_sdio_reset(m);
    nds_dsp_reset(m);
    nds_i2c_reset(m);
    nds_tsc_reset(m);
    nds_mic_reset(m);
    nds_gpio_reset(m);
    nds_sdmmc_reset(m);
    nds_aes_reset(m);
}

void nds_dsidev_attach(rl_nds *m)
{
    nds_i2c_attach(m);
    nds_mic_attach(m);
    nds_sdmmc_attach(m);
}
