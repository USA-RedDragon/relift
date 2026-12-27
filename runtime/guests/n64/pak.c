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

#include <stdlib.h>
#include <string.h>

enum { PAK_NONE, PAK_CONTROLLER, PAK_RUMBLE, PAK_BIO, PAK_TRANSFER };

static const char *const kinds[] = {"none", "controller", "rumble", "bio", "transfer"};
enum { KIND_COUNT = sizeof kinds / sizeof kinds[0] };
static const rl_setting_def settings[] = {
    {.key = "n64.p1.pak", .type = RL_SETTING_ENUM, .choices = kinds, .nchoices = KIND_COUNT, .apply = RL_APPLY_LIVE},
    {.key = "n64.p2.pak", .type = RL_SETTING_ENUM, .choices = kinds, .nchoices = KIND_COUNT, .apply = RL_APPLY_LIVE},
    {.key = "n64.p3.pak", .type = RL_SETTING_ENUM, .choices = kinds, .nchoices = KIND_COUNT, .apply = RL_APPLY_LIVE},
    {.key = "n64.p4.pak", .type = RL_SETTING_ENUM, .choices = kinds, .nchoices = KIND_COUNT, .apply = RL_APPLY_LIVE},
};

static const rl_setting_def transfer_path[] = {
    {.key = "n64.p1.transfer_rom", .type = RL_SETTING_STRING},
    {.key = "n64.p2.transfer_rom", .type = RL_SETTING_STRING},
    {.key = "n64.p3.transfer_rom", .type = RL_SETTING_STRING},
    {.key = "n64.p4.transfer_rom", .type = RL_SETTING_STRING},
};

void rl_n64_pak_declare(void)
{
    rl_settings_declare(settings, sizeof settings / sizeof settings[0]);
    rl_settings_declare(transfer_path, sizeof transfer_path / sizeof transfer_path[0]);
}

enum { GB_ROM_BANK = 0x4000, GB_RAM_BANK = 0x2000, TPAK_ROM, TPAK_MBC1 };

struct n64_transfer {
    size_t rom_banks, ram_size;
    uint8_t *ram;
    unsigned mapper, rom_bank, high;
    bool ram_enabled, ram_mode;
    uint8_t rom[];
};

static void transfer_free(n64_pak *p)
{
    if (p->transfer) {
        free(p->transfer->ram);
        free(p->transfer);
        p->transfer = NULL;
    }
}

void rl_n64_pak_free(rl_n64 *m)
{
    for (unsigned i = 0; i < 4; ++i)
        transfer_free(&m->pif.pak[i]);
}

static n64_transfer *transfer_image(FILE *f)
{
    const size_t ram_sizes[] = {0, 0, 0x2000, 0x8000};
    uint8_t header[0x150];
    if (fread(header, 1, sizeof header, f) != sizeof header || header[0x148] > 6 ||
        header[0x149] >= sizeof ram_sizes / sizeof *ram_sizes)
        return NULL;
    unsigned type = header[0x147];
    size_t banks = (size_t)2u << header[0x148];
    size_t ram = ram_sizes[header[0x149]];
    bool mbc1 = type >= 1 && type <= 3;
    if (header[0x149] == 1 || (!mbc1 && type != 0) || (!mbc1 && banks != 2) ||
        ((type >= 2) != (ram != 0)))
        return NULL;
    size_t bytes = banks * GB_ROM_BANK;
    if (fseek(f, 0, SEEK_END) || ftell(f) != (long)bytes || fseek(f, 0, SEEK_SET))
        return NULL;
    n64_transfer *c = calloc(1, sizeof *c + bytes);
    if (!c)
        return NULL;
    if (fread(c->rom, 1, bytes, f) != bytes || fgetc(f) != EOF || ferror(f)) {
        free(c);
        return NULL;
    }
    c->rom_banks = banks;
    c->ram_size = ram;
    c->mapper = mbc1 ? TPAK_MBC1 : TPAK_ROM;
    if (ram && !(c->ram = calloc(1, ram))) {
        free(c);
        return NULL;
    }
    return c;
}

static void transfer_load(n64_pak *p, unsigned port)
{
    transfer_free(p);
    const char *path = rl_setting_str(transfer_path[port].key);
    if (!path || !*path)
        return;
    FILE *f = rl_file_save_open(path);
    if (f) {
        p->transfer = transfer_image(f);
        fclose(f);
    }
    if (!p->transfer)
        rl_log(RL_LOG_WARN, "n64", "Transfer Pak on port %u could not open a supported Game Boy cartridge", port + 1);
}

static void transfer_reset(n64_transfer *c)
{
    c->ram_enabled = c->ram_mode = false;
    c->rom_bank = 1;
    c->high = 0;
}

static size_t transfer_ram_index(const n64_transfer *c, unsigned addr)
{
    return ((c->ram_mode ? c->high : 0u) * GB_RAM_BANK + addr - 0xA000u) % c->ram_size;
}

static uint8_t transfer_cart_read(const n64_transfer *c, unsigned addr)
{
    if (addr < 0x8000u) {
        unsigned bank = addr >= GB_ROM_BANK;
        if (c->mapper == TPAK_MBC1) {
            unsigned high = c->high << 5;
            bank = bank ? high | c->rom_bank : c->ram_mode ? high : 0;
        }
        return c->rom[(bank % c->rom_banks) * GB_ROM_BANK + (addr & (GB_ROM_BANK - 1u))];
    }
    if (addr >= 0xA000u && addr < 0xC000u && c->ram_enabled && c->ram_size)
        return c->ram[transfer_ram_index(c, addr)];
    return 0xFFu;
}

static void transfer_cart_write(n64_transfer *c, unsigned addr, uint8_t byte)
{
    if (c->mapper != TPAK_MBC1)
        return;
    if (addr < 0x2000u)
        c->ram_enabled = (byte & 15u) == 0xAu;
    else if (addr < 0x4000u)
        c->rom_bank = (byte & 31u) ? byte & 31u : 1u;
    else if (addr < 0x6000u)
        c->high = byte & 3u;
    else if (addr < 0x8000u)
        c->ram_mode = (byte & 1u) != 0;
    else if (addr >= 0xA000u && addr < 0xC000u && c->ram_enabled && c->ram_size)
        c->ram[transfer_ram_index(c, addr)] = byte;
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
    m->pif.pak[port].transfer_power = false;
    m->pif.pak[port].transfer_cart = false;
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
        if (kind == PAK_TRANSFER)
            transfer_load(p, i);
        else
            transfer_free(p);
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

static void transfer_read(const n64_pak *p, unsigned address, uint8_t *data, unsigned n)
{
    if (!p->transfer_power || address < 0x8000u)
        return;
    if (address < 0xA000u)
        memset(data, 0x84, n);
    else if (address < 0xB000u)
        memset(data, p->transfer_bank, n);
    else if (address < 0xC000u)
        memset(data, 0x80u | (p->transfer ? 0u : 0x40u) | p->transfer_cart, n);
    else if (p->transfer_cart) {
        unsigned offset = p->transfer_bank * GB_ROM_BANK + address - 0xC000u;
        for (unsigned i = 0; i < n; ++i)
            data[i] = p->transfer ? transfer_cart_read(p->transfer, offset + i) : 0xFFu;
    }
}

static void transfer_write(n64_pak *p, unsigned address, const uint8_t *payload, unsigned n)
{
    uint8_t data = payload[0];
    if (address >= 0x8000u && address < 0xA000u) {
        if (data == 0x84u && !p->transfer_power) {
            p->transfer_power = true;
            p->transfer_bank = 3;
            p->transfer_cart = false;
        } else if (data == 0xFEu) {
            p->transfer_power = false;
            p->transfer_cart = false;
        }
    } else if (p->transfer_power && address >= 0xA000u && address < 0xB000u) {
        p->transfer_bank = data > 3 ? 0 : data;
    } else if (p->transfer_power && address >= 0xB000u && address < 0xC000u) {
        bool enable = (data & 1u) != 0;
        if (enable && !p->transfer_cart && p->transfer)
            transfer_reset(p->transfer);
        p->transfer_cart = enable;
    } else if (p->transfer_power && p->transfer_cart && p->transfer && address >= 0xC000u) {
        unsigned offset = p->transfer_bank * GB_ROM_BANK + address - 0xC000u;
        for (unsigned i = 0; i < n; ++i)
            transfer_cart_write(p->transfer, offset + i, payload[i]);
    }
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
    } else if (p->kind == PAK_TRANSFER)
        transfer_read(p, address, data, n);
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
    } else if (p->kind == PAK_TRANSFER)
        transfer_write(p, address, data, n);
}
