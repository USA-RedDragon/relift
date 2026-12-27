/**
 * @file pak.c
 * @brief Standard 32 KiB Controller Pak, Rumble Pak and virtual Bio Sensor.
 * The Bio Sensor's register values and modeled pulse width follow ares'
 * N64 controller model: https://github.com/ares-emulator/ares/blob/master/ares/n64/controller/gamepad/bio-sensor.cpp.
 * https://n64brew.dev/wiki/Controller_Pak/Filesystem describes the blank image.
 * https://n64brew.dev/wiki/Rumble_Pak describes the identification and motor ranges.
 * https://n64brew.dev/wiki/Joybus_Protocol describes accessory status and checksums.
 */
#include "n64_int.h"

#include <relift/pad_audio.h>
#include <relift/settings.h>

#include <string.h>

enum { PAK_NONE, PAK_CONTROLLER, PAK_RUMBLE, PAK_BIO };

static const char *const kinds[] = {"none", "controller", "rumble", "bio"};
enum { KIND_COUNT = sizeof kinds / sizeof kinds[0] };
static const rl_setting_def settings[] = {
    {.key = "n64.p1.pak", .type = RL_SETTING_ENUM, .choices = kinds, .nchoices = KIND_COUNT, .apply = RL_APPLY_LIVE},
    {.key = "n64.p2.pak", .type = RL_SETTING_ENUM, .choices = kinds, .nchoices = KIND_COUNT, .apply = RL_APPLY_LIVE},
    {.key = "n64.p3.pak", .type = RL_SETTING_ENUM, .choices = kinds, .nchoices = KIND_COUNT, .apply = RL_APPLY_LIVE},
    {.key = "n64.p4.pak", .type = RL_SETTING_ENUM, .choices = kinds, .nchoices = KIND_COUNT, .apply = RL_APPLY_LIVE},
};

void rl_n64_pak_declare(void)
{
    rl_settings_declare(settings, sizeof settings / sizeof settings[0]);
}

static void format(rl_n64 *m, unsigned port)
{
    n64_pak *p = &m->pif.pak[port];
    uint8_t id[32] = {0};
    uint32_t serial = 2166136261u ^ port;
    for (size_t i = 0; m->rom && i < m->rom_len && i < 64; ++i)
        serial = (serial ^ m->rom[i]) * 16777619u;
    for (unsigned i = 0; i < 4; ++i)
        id[i] = (uint8_t)(serial >> (24 - i * 8));
    id[25] = 1;
    id[26] = 1;
    uint32_t sum = 0;
    for (unsigned i = 0; i < 28; i += 2)
        sum += (uint32_t)id[i] << 8 | id[i + 1];
    uint16_t inverse = (uint16_t)(0xFFF2u - sum);
    id[28] = (uint8_t)(sum >> 8);
    id[29] = (uint8_t)sum;
    id[30] = (uint8_t)(inverse >> 8);
    id[31] = (uint8_t)inverse;
    static const unsigned copies[] = {0x20, 0x60, 0x80, 0xC0};
    for (unsigned i = 0; i < sizeof copies / sizeof copies[0]; ++i)
        memcpy(p->ram + copies[i], id, sizeof id);
    for (unsigned page = 5; page < 128; ++page)
        p->ram[0x100u + page * 2 + 1] = 3;
    p->ram[0x101u] = (uint8_t)((128 - 5) * 3);
    memcpy(p->ram + 0x200u, p->ram + 0x100u, 0x100u);
    p->formatted = true;
}

static void motor(rl_n64 *m, unsigned port, bool on)
{
    n64_pak *p = &m->pif.pak[port];
    if (p->rumbling == on)
        return;
    p->rumbling = on;
    const rl_haptic haptic = {.low_amp = on ? 1.0f : 0.0f, .low_freq = 160.0f};
    rl_pad_haptics(port, 0, &haptic);
}

void rl_n64_pak_disconnect(rl_n64 *m, unsigned port)
{
    motor(m, port, false);
    m->pif.pak[port].probe = false;
    m->pif.pak[port].changed = true;
    m->pif.pak[port].address_error = false;
}

void rl_n64_pak_refresh(rl_n64 *m)
{
    for (unsigned i = 0; i < 4; ++i) {
        n64_pak *p = &m->pif.pak[i];
        unsigned kind = rl_setting_enum(settings[i].key);
        if (p->kind == kind)
            continue;
        rl_n64_pak_disconnect(m, i);
        p->kind = (uint8_t)kind;
        if (kind == PAK_CONTROLLER && !p->formatted)
            format(m, i);
        else if (kind == PAK_BIO)
            p->bio_start = rl_n64_now(m);
    }
}

uint8_t rl_n64_pak_status(rl_n64 *m, unsigned port)
{
    n64_pak *p = &m->pif.pak[port];
    uint8_t status = p->kind == PAK_NONE ? 2u : p->changed ? 3u : 1u;
    if (p->address_error)
        status |= 4u;
    p->changed = false;
    p->address_error = false;
    return status;
}

bool rl_n64_pak_address(rl_n64 *m, unsigned port, uint16_t encoded)
{
    static const uint8_t polynomial[] = {0x15, 0x1F, 0x0B, 0x16, 0x19, 0x07, 0x0E, 0x1C, 0x0D, 0x1A, 0x01};
    n64_pak *p = &m->pif.pak[port];
    if (p->kind == PAK_NONE || p->changed)
        return false;
    uint8_t check = 0;
    for (unsigned i = 0; i < sizeof polynomial; ++i)
        if (encoded & (1u << (i + 5)))
            check ^= polynomial[i];
    p->address_error = check != (encoded & 31u);
    return !p->address_error;
}

void rl_n64_pak_read(const rl_n64 *m, unsigned port, unsigned address, uint8_t *data, unsigned n)
{
    const n64_pak *p = &m->pif.pak[port];
    if (p->kind == PAK_CONTROLLER && address < RL_N64_PAK_SIZE)
        memcpy(data, p->ram + address, n);
    else if (p->kind == PAK_RUMBLE && address >= 0x8000u) {
        uint8_t value = address < 0xC000u ? (p->probe ? 0x80u : 0u) : (p->rumbling ? 0xFFu : 0u);
        memset(data, value, n);
    } else if (p->kind == PAK_BIO && address >= 0x8000u) {
        uint64_t now = rl_n64_now(m);
        uint64_t age = now >= p->bio_start ? now - p->bio_start : 0;
        uint8_t pulse = age % RL_N64_HZ < RL_N64_HZ / 5u ? 0u : 3u;
        memset(data, address < 0xC000u ? 0x81u : pulse, n);
    }
}

void rl_n64_pak_write(rl_n64 *m, unsigned port, unsigned address, const uint8_t *data, unsigned n)
{
    n64_pak *p = &m->pif.pak[port];
    if (p->kind == PAK_CONTROLLER && address < RL_N64_PAK_SIZE && memcmp(p->ram + address, data, n)) {
        memcpy(p->ram + address, data, n);
        rl_n64_cart_touch(m, (uint8_t)(SAVE_PAK1 << port));
    } else if (p->kind == PAK_RUMBLE && address >= 0x8000u) {
        if (address < 0xC000u)
            p->probe = data[0] == 0x80u;
        else
            motor(m, port, (data[0] & 1u) != 0);
    }
}
