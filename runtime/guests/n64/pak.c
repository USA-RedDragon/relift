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
#if defined(RL_N64_GB_CART)
#include "../gb/cart_flash.h"
#include "transfer_cart.h"
#endif

#include <relift/datacheck.h>
#include <relift/pad_audio.h>
#include <relift/settings.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

enum { GB_ROM_BANK = 0x4000, GB_RAM_BANK = 0x2000 };
enum { TPAK_ROM, TPAK_MBC1, TPAK_MBC2, TPAK_MBC3, TPAK_MBC5 };

struct n64_transfer {
    size_t rom_banks, ram_size;
    uint8_t *ram;
#if defined(RL_N64_GB_CART)
    rlgbcart *shared;
    rl_gb_flash_store flash;
    bool has_flash;
#endif
    unsigned mapper, rom_bank, high;
    bool ram_enabled, ram_mode, multicart, has_clock, rumble_board, battery, dirty, save_blocked;
    uint64_t changed;
    char identity[65];
    uint64_t clock_stamp;
    uint8_t clock[5], latched[5], latch_write;
    uint8_t rom[];
};

static void transfer_free(n64_pak *p)
{
    if (p->transfer) {
#if defined(RL_N64_GB_CART)
        if (p->transfer->shared) {
            n64_transfer *c = p->transfer;
            if (c->flash.writable && c->flash.pending && !rl_gb_flash_flush(&c->flash, false, c->shared, rlgbcart_flash_export))
                rl_log(RL_LOG_WARN, "n64", "could not write the save %s", c->flash.path);
            rl_file_save_unlock(c->flash.lease);
            rlgbcart_close(p->transfer->shared);
        }
        else
#endif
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

static bool transfer_mbc1_multicart(const n64_transfer *c)
{
    if (c->rom_banks != 64)
        return false;
    enum { LOGO_OFFSET = 0x104, LOGO_BYTES = 48 };
    const uint8_t *logo = c->rom + LOGO_OFFSET;
    static const uint8_t blank[LOGO_BYTES];
    if (memcmp(logo, blank, LOGO_BYTES) == 0)
        return false;
    unsigned hits = 0;
    for (unsigned bank = 16; bank < 64; bank += 16)
        hits += memcmp(c->rom + bank * GB_ROM_BANK + LOGO_OFFSET, logo, LOGO_BYTES) == 0;
    return hits >= 2;
}

static n64_transfer *transfer_image(FILE *f)
{
    static const size_t ram_sizes[] = {0, 0, 0x2000, 0x8000, 0x20000, 0x10000};
    uint8_t header[0x150];
    if (fread(header, 1, sizeof header, f) != sizeof header || header[0x148] > 8 ||
        header[0x149] >= sizeof ram_sizes / sizeof *ram_sizes || header[0x149] == 1)
        return NULL;
    unsigned type = header[0x147];
    size_t banks = (size_t)2u << header[0x148];
    size_t ram = ram_sizes[header[0x149]];
    unsigned mapper, max_banks, max_ram;
    bool external_ram, has_clock = type == 0x0F || type == 0x10;
    bool rumble_board = type >= 0x1C && type <= 0x1E;
    if (type <= 3) {
        mapper = type ? TPAK_MBC1 : TPAK_ROM;
        max_banks = type ? 128 : 2;
        max_ram = 0x8000;
        external_ram = type >= 2;
    } else if (type == 5 || type == 6) {
        mapper = TPAK_MBC2;
        max_banks = 16;
        max_ram = 0;
        external_ram = false;
    } else if (type >= 0x0F && type <= 0x13) {
        mapper = TPAK_MBC3;
        max_banks = ram == 0x10000 ? 256 : 128;
        max_ram = 0x10000;
        external_ram = type != 0x0F && type != 0x11;
    } else if (type >= 0x19 && type <= 0x1E) {
        mapper = TPAK_MBC5;
        max_banks = 512;
        max_ram = rumble_board ? 0x10000 : 0x20000;
        external_ram = type != 0x19 && type != 0x1C;
#if defined(RL_N64_GB_CART)
    } else if (type == 0x20 || type == 0xFF) {
        mapper = TPAK_ROM;
        max_banks = 64;
        max_ram = 0x8000;
        external_ram = true;
#endif
    } else {
        return NULL;
    }
    if (banks > max_banks || ram > max_ram || external_ram != (ram != 0))
        return NULL;
    if (mapper == TPAK_MBC2)
        ram = 512;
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
    c->mapper = mapper;
    c->multicart = mapper == TPAK_MBC1 && transfer_mbc1_multicart(c);
    c->has_clock = has_clock;
    c->rumble_board = rumble_board;
    c->battery = type == 3 || type == 6 || has_clock || type == 0x13 || type == 0x1B || type == 0x1E;
#if defined(RL_N64_GB_CART)
    if (type == 0x20 || type == 0xFF) {
        c->shared = rlgbcart_open(c->rom, bytes);
        if (!c->shared) {
            free(c);
            return NULL;
        }
        (void)rlgbcart_sram(c->shared, &c->ram_size);
        c->battery = true;
        rl_data_sha256(c->rom, bytes, c->identity);
        c->has_flash = type == 0x20;
        if (c->has_flash && !rl_gb_flash_open(&c->flash, c->identity, c->shared, rlgbcart_flash_import))
            rl_log(RL_LOG_WARN, "n64", "could not load the save %s; leaving it untouched", c->flash.path);
        return c;
    }
#endif
    if (c->battery)
        rl_data_sha256(c->rom, bytes, c->identity);
    time_t now = has_clock ? time(NULL) : 0;
    c->clock_stamp = now < 0 ? 0 : (uint64_t)now;
    if (ram && !(c->ram = calloc(1, ram))) {
        free(c);
        return NULL;
    }
    return c;
}

static void transfer_load(n64_pak *p, unsigned port)
{
    if (p->transfer)
        return;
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

#if defined(RL_N64_GB_CART)
static void transfer_flash_changed(n64_transfer *c)
{
    if (!c->flash.writable && !c->flash.pending)
        rl_log(RL_LOG_WARN, "n64", "could not write the save %s", c->flash.path);
    c->flash.pending = true;
}
#endif

static void transfer_reset(n64_transfer *c)
{
#if defined(RL_N64_GB_CART)
    if (c->shared) {
        int32_t result = rlgbcart_reset(c->shared);
        if (result < 0) {
            c->flash.writable = false;
            c->flash.pending = true;
            rl_log(RL_LOG_WARN, "n64", "Transfer Pak flash %s failed on reset; leaving the save untouched",
                   result == -1 ? "export" : "import");
        } else if (result > 0) {
            transfer_flash_changed(c);
        }
        return;
    }
#endif
    c->ram_enabled = c->ram_mode = false;
    c->rom_bank = 1;
    c->high = 0;
    c->latch_write = 0xFF;
}

static void transfer_clock_update(n64_transfer *c)
{
    time_t wall = time(NULL);
    if (wall < 0)
        return;
    uint64_t now = (uint64_t)wall;
    uint64_t elapsed = now > c->clock_stamp ? now - c->clock_stamp : 0;
    c->clock_stamp = now;
    if ((c->clock[4] & 0x40u) || !elapsed)
        return;
    unsigned days = ((c->clock[4] & 1u) << 8) | c->clock[3];
    uint64_t seconds = ((days * 24u + c->clock[2]) * 60u + c->clock[1]) * 60u + c->clock[0] + elapsed;
    uint64_t day = seconds / 86400u;
    c->clock[0] = (uint8_t)(seconds % 60u);
    c->clock[1] = (uint8_t)(seconds / 60u % 60u);
    c->clock[2] = (uint8_t)(seconds / 3600u % 24u);
    c->clock[3] = (uint8_t)day;
    c->clock[4] = (uint8_t)((c->clock[4] & 0xC0u) | ((day >> 8) & 1u) | (day >= 512 ? 0x80u : 0u));
}

static unsigned transfer_ram_bank(const n64_transfer *c)
{
    if (c->mapper == TPAK_MBC1)
        return c->ram_mode ? c->high : 0;
    return c->high;
}

static size_t transfer_ram_index(const n64_transfer *c, unsigned addr)
{
    return (transfer_ram_bank(c) * GB_RAM_BANK + addr - 0xA000u) % c->ram_size;
}

static bool transfer_ram_selected(const n64_transfer *c)
{
    return c->ram_size && (c->mapper != TPAK_MBC3 || c->high < (c->ram_size == 0x10000 ? 8u : 4u));
}

static uint8_t transfer_cart_read(const n64_transfer *c, unsigned addr)
{
#if defined(RL_N64_GB_CART)
    if (c->shared)
        return rlgbcart_read(c->shared, (uint16_t)addr);
#endif
    if (addr < 0x8000u) {
        unsigned bank = addr >= GB_ROM_BANK ? c->rom_bank : 0;
        if (c->mapper == TPAK_MBC1) {
            unsigned bits = c->multicart ? 4u : 5u;
            unsigned high = c->high << bits;
            unsigned low = c->rom_bank & ((1u << bits) - 1u);
            bank = addr >= GB_ROM_BANK ? high | low : c->ram_mode ? high : 0;
        }
        return c->rom[(bank % c->rom_banks) * GB_ROM_BANK + (addr & (GB_ROM_BANK - 1u))];
    }
    if (addr < 0xA000u || addr >= 0xC000u || !c->ram_enabled)
        return 0xFFu;
    if (c->mapper == TPAK_MBC2)
        return (uint8_t)(0xF0u | c->ram[addr & 0x1FFu]);
    if (c->has_clock && c->high >= 8 && c->high <= 12)
        return c->latched[c->high - 8];
    return transfer_ram_selected(c) ? c->ram[transfer_ram_index(c, addr)] : 0xFFu;
}

static void transfer_control(n64_transfer *c, unsigned addr, uint8_t byte)
{
    if (c->mapper == TPAK_ROM)
        return;
    if (c->mapper == TPAK_MBC2) {
        if (addr < 0x4000u) {
            if (addr & 0x100u)
                c->rom_bank = (byte & 15u) ? byte & 15u : 1u;
            else
                c->ram_enabled = (byte & 15u) == 0xAu;
        }
        return;
    }
    if (addr < 0x2000u) {
        c->ram_enabled = (byte & 15u) == 0xAu;
    } else if (addr < 0x4000u) {
        if (c->mapper == TPAK_MBC5) {
            c->rom_bank = addr < 0x3000u ? (c->rom_bank & 0x100u) | byte
                                        : (c->rom_bank & 0xFFu) | ((byte & 1u) << 8);
        } else {
            unsigned mask = c->mapper == TPAK_MBC1 ? 31u : c->rom_banks == 256 ? 255u : 127u;
            c->rom_bank = (byte & mask) ? byte & mask : 1;
        }
    } else if (addr < 0x6000u) {
        c->high = byte & (c->mapper == TPAK_MBC1 ? 3u : c->rumble_board ? 7u : 15u);
    } else if (c->mapper == TPAK_MBC1) {
        c->ram_mode = (byte & 1u) != 0;
    } else if (c->has_clock) {
        if (!c->latch_write && byte == 1) {
            transfer_clock_update(c);
            memcpy(c->latched, c->clock, sizeof c->clock);
        }
        c->latch_write = byte;
    }
}

static void transfer_cart_write(n64_transfer *c, unsigned addr, uint8_t byte, uint64_t tick)
{
#if defined(RL_N64_GB_CART)
    if (c->shared) {
        if (rlgbcart_write(c->shared, (uint16_t)addr, byte) && !c->save_blocked) {
            c->dirty = true;
            c->changed = tick;
        }
        if (c->has_flash && rlgbcart_flash_take_dirty(c->shared)) {
            transfer_flash_changed(c);
            if (c->flash.writable)
                c->changed = tick;
        }
        return;
    }
#endif
    if (addr < 0x8000u) {
        transfer_control(c, addr, byte);
    } else if (addr >= 0xA000u && addr < 0xC000u && c->ram_enabled) {
        if (c->mapper == TPAK_MBC2) {
            uint8_t *dst = &c->ram[addr & 0x1FFu];
            byte &= 15u;
            if (*dst == byte)
                return;
            *dst = byte;
        } else if (c->has_clock && c->high >= 8 && c->high <= 12) {
            static const uint8_t masks[] = {0x3F, 0x3F, 0x1F, 0xFF, 0xC1};
            unsigned reg = c->high - 8;
            transfer_clock_update(c);
            c->clock[reg] = byte & masks[reg];
        } else if (transfer_ram_selected(c)) {
            uint8_t *dst = &c->ram[transfer_ram_index(c, addr)];
            if (*dst == byte)
                return;
            *dst = byte;
        } else {
            return;
        }
        if (c->battery && !c->save_blocked) {
            c->dirty = true;
            c->changed = tick;
        }
    }
}

static bool transfer_save_path(char *path, size_t cap, const char *base, const n64_transfer *c, unsigned port)
{
    int n = snprintf(path, cap, "%s.p%u.%s.tpk", base, port + 1, c->identity);
    return n >= 0 && (size_t)n < cap;
}

bool rl_n64_transfer_save_dirty(const rl_n64 *m, uint64_t *changed)
{
    bool dirty = false;
    for (unsigned i = 0; i < 4; ++i) {
        const n64_transfer *c = m->pif.pak[i].transfer;
        if (!c)
            continue;
        bool pending = c->dirty;
#if defined(RL_N64_GB_CART)
        pending |= c->flash.writable && c->flash.pending;
#endif
        if (pending) {
            dirty = true;
            if (changed && c->changed > *changed)
                *changed = c->changed;
        }
    }
    return dirty;
}

static int transfer_save_file(n64_transfer *c, const char *path, bool write)
{
    size_t ram_size = c->ram_size;
    uint8_t *ram = c->ram;
#if defined(RL_N64_GB_CART)
    if (c->shared)
        ram = rlgbcart_sram(c->shared, &ram_size);
#endif
    size_t n = ram_size + (c->has_clock ? 13u : 0u);
    uint8_t *bytes = malloc(n ? n : 1);
    if (!bytes)
        return -1;
    uint8_t *rtc = bytes + ram_size;
    bool ok;
    if (write) {
        if (ram_size)
            memcpy(bytes, ram, ram_size);
        if (c->has_clock) {
            transfer_clock_update(c);
            memcpy(rtc, c->clock, 5);
            for (unsigned b = 0; b < 8; ++b)
                rtc[5 + b] = (uint8_t)(c->clock_stamp >> (8u * b));
        }
        ok = rl_n64_write_file(path, bytes, n);
    } else {
        FILE *file = rl_file_save_open(path);
        if (!file) {
            int result = errno == ENOENT ? 0 : -1;
            free(bytes);
            return result;
        }
        ok = fread(bytes, 1, n, file) == n && fgetc(file) == EOF && !ferror(file);
        if (fclose(file) != 0)
            ok = false;
        if (ok && c->has_clock) {
            ok = !(rtc[0] & 0xC0u) && !(rtc[1] & 0xC0u) && !(rtc[2] & 0xE0u) && !(rtc[4] & 0x3Eu);
            if (ok) {
                memcpy(c->clock, rtc, 5);
                c->clock_stamp = 0;
                for (unsigned b = 0; b < 8; ++b)
                    c->clock_stamp |= (uint64_t)rtc[5 + b] << (8u * b);
                transfer_clock_update(c);
            }
        }
        if (ok && ram_size) {
            if (c->mapper == TPAK_MBC2)
                for (size_t b = 0; b < ram_size; ++b)
                    bytes[b] &= 15u;
            memcpy(ram, bytes, ram_size);
        }
    }
    free(bytes);
    return ok ? 1 : -1;
}

int rl_n64_transfer_save(rl_n64 *m, const char *base, bool write)
{
    size_t cap = strlen(base) + sizeof ".p1..tpk" + 64;
    char *path = malloc(cap);
    int saved = 0;
    bool failed = write && !path;
    for (unsigned i = 0; i < 4; ++i) {
        if (!write)
            transfer_load(&m->pif.pak[i], i);
        n64_transfer *c = m->pif.pak[i].transfer;
#if defined(RL_N64_GB_CART)
        if (write && c && c->flash.writable && c->flash.pending) {
            if (rl_gb_flash_flush(&c->flash, false, c->shared, rlgbcart_flash_export))
                saved++;
            else {
                failed = true;
                rl_log(RL_LOG_WARN, "n64", "could not write the save %s", c->flash.path);
            }
        }
#endif
        if (!c || !c->battery || (write && !c->dirty))
            continue;
        if (c->save_blocked) {
            failed |= !write;
            continue;
        }
        int result = path && transfer_save_path(path, cap, base, c, i) ? transfer_save_file(c, path, write) : -1;
        if (result < 0) {
            failed = true;
            if (!write) {
                c->save_blocked = true;
                c->dirty = false;
                rl_log(RL_LOG_WARN, "n64", "Transfer Pak port %u: could not load its save; saving is disabled", i + 1);
            }
        } else if (result > 0) {
            c->dirty = false;
            saved++;
        }
    }
    free(path);
    return failed ? -1 : saved;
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
    m->pif.pak[port].transfer_reset_state = 0;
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
    if (p->kind == PAK_TRANSFER)
        return true;
    uint8_t check = 0;
    for (unsigned i = 0; i < sizeof polynomial; ++i)
        if (encoded & (1u << (i + 5)))
            check ^= polynomial[i];
    p->address_error = check != (encoded & 31u);
    return !p->address_error;
}

enum transfer_reset_phase {
    TP_RESET_NONE,
    TP_RESET_END,
    TP_RESET_LATCHED,
    TP_RESET_ACTIVE,
    TP_RESET_START,
};

static uint8_t transfer_status(n64_pak *p)
{
    uint8_t status = (uint8_t)(0x80u | (p->transfer ? 0u : 0x40u) | p->transfer_cart);
    switch (p->transfer_reset_state) {
    case TP_RESET_START:
        p->transfer_reset_state = TP_RESET_ACTIVE;
        return status;
    case TP_RESET_ACTIVE:
        p->transfer_reset_state = TP_RESET_LATCHED;
        return status | 0x0Cu;
    case TP_RESET_LATCHED:
        if (!p->transfer_cart)
            p->transfer_reset_state = TP_RESET_END;
        return status | 0x08u;
    case TP_RESET_END:
        p->transfer_reset_state = TP_RESET_NONE;
        return status | 0x04u;
    default:
        return status;
    }
}

static void transfer_read(n64_pak *p, unsigned address, uint8_t *data, unsigned n)
{
    if (!p->transfer_power || address < 0x8000u)
        return;
    if (address < 0xA000u)
        memset(data, 0x84, n);
    else if (address < 0xB000u)
        memset(data, p->transfer_bank, n);
    else if (address < 0xC000u)
        memset(data, transfer_status(p), n);
    else if (p->transfer_cart) {
        unsigned offset = p->transfer_bank * GB_ROM_BANK + address - 0xC000u;
        for (unsigned i = 0; i < n; ++i)
            data[i] = p->transfer ? transfer_cart_read(p->transfer, offset + i) : 0xFFu;
    }
}

static void transfer_write(n64_pak *p, unsigned address, const uint8_t *payload, unsigned n, uint64_t tick)
{
    uint8_t data = payload[0];
    if (address >= 0x8000u && address < 0xA000u) {
        if (data == 0x84u && !p->transfer_power) {
            p->transfer_power = true;
            p->transfer_bank = 0;
            p->transfer_cart = false;
            p->transfer_reset_state = TP_RESET_NONE;
        } else if (data == 0xFEu) {
            p->transfer_power = false;
            p->transfer_cart = false;
        }
    } else if (p->transfer_power && address >= 0xA000u && address < 0xB000u) {
        p->transfer_bank = data > 3 ? 0 : data;
    } else if (p->transfer_power && address >= 0xB000u && address < 0xC000u) {
        bool enable = (data & 1u) != 0;
        if (enable && !p->transfer_cart && p->transfer) {
            transfer_reset(p->transfer);
            p->transfer_reset_state = TP_RESET_START;
        } else if (!enable && p->transfer_cart && p->transfer)
            p->transfer_reset_state = TP_RESET_LATCHED;
        p->transfer_cart = enable;
    } else if (p->transfer_power && p->transfer_cart && p->transfer && address >= 0xC000u) {
        unsigned offset = p->transfer_bank * GB_ROM_BANK + address - 0xC000u;
        for (unsigned i = 0; i < n; ++i)
            transfer_cart_write(p->transfer, offset + i, payload[i], tick);
    }
}

void rl_n64_pak_read(rl_n64 *m, unsigned port, unsigned address, uint8_t *data, unsigned n)
{
    n64_pak *p = &m->pif.pak[port];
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
        transfer_write(p, address, data, n, rl_n64_now(m));
}
