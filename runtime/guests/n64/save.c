/**
 * @file save.c
 * @brief The cartridge's save memory on disk: the raw images emulators and
 * flash carts use (EEPROM 512 or 2048 bytes as .eep, SRAM 32 KiB as .sra,
 * Flash 128 KiB as .fla) next to each other under one base path, written
 * only for the stores the game changed, atomically, a while after the last
 * change and at exit. A store is not looked up in any table: the machine
 * finds out which chips the game uses from what it does, and a file found
 * at load says which one a saved game used before.
 */
#include "n64_int.h"

#include <relift/datacheck.h>
#include <relift/settings.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EEPROM_SMALL = 512, EEPROM_LARGE = 2048, FLASH_LEN = 0x20000 };

static const struct {
    uint8_t store;
    const char *ext;
/* coverage: n64/modes save.detect save.files */
} stores[] = {
    {SAVE_EEPROM, ".eep"}, {SAVE_SRAM, ".sra"}, {SAVE_FLASH, ".fla"}, {SAVE_PAK1, ".p1.mpk"},
    {SAVE_PAK2, ".p2.mpk"}, {SAVE_PAK3, ".p3.mpk"}, {SAVE_PAK4, ".p4.mpk"}, {SAVE_RTC, ".rtc"},
};

enum { SAVE_EXT_SPACE = sizeof ".p1.mpk" };

static n64_pak *saved_pak(rl_n64 *m, uint8_t store)
{
    for (unsigned i = 0; i < 4; ++i)
        if (store == (SAVE_PAK1 << i))
            return &m->pif.pak[i];
    return NULL;
}

static uint8_t *data_of(rl_n64 *m, uint8_t store, size_t *len)
{
    n64_pak *p = saved_pak(m, store);
    if (p) {
        *len = sizeof p->ram;
        return p->ram;
    }
    switch (store) {
    case SAVE_EEPROM:
        *len = m->cart.eeprom_len;
        return m->cart.eeprom;
    case SAVE_SRAM:
        *len = m->cart.sram_len;
        return m->cart.sram;
    default:
        *len = FLASH_LEN;
        return m->cart.flash;
    }
}

bool rl_n64_save_dirty(const rl_n64 *m)
{
    return m->cart.dirty != 0 || rl_n64_transfer_save_dirty(m, NULL);
}

static int load_store(rl_n64 *m, uint8_t store, const uint8_t *data, size_t len)
{
    if (!data)
        return -1;
    if (store == SAVE_RTC) {
        if (!rl_n64_rtc_save_load(m, data, len))
            return -1;
        m->cart.dirty &= (uint8_t)~SAVE_RTC;
        return 0;
    }
    if (store == SAVE_EEPROM) {
        if (len != EEPROM_SMALL && len != EEPROM_LARGE)
            return -1;
        memset(m->cart.eeprom, 0xFF, sizeof m->cart.eeprom);
        m->cart.eeprom_len = (uint32_t)len;
    }
    if (store == SAVE_SRAM) {
        if (len != RL_N64_SRAM_BANK && len != RL_N64_SRAM_BANKED)
            return -1;
        m->cart.sram_len = (uint32_t)len;
    }
    size_t n;
    uint8_t *out = data_of(m, store, &n);
    if (len != n)
        return -1;
    memcpy(out, data, len);
    n64_pak *p = saved_pak(m, store);
    if (p)
        p->formatted = true;
    if (store == SAVE_FLASH)
        m->cart.flash_armed = true;
    m->cart.dirty &= (uint8_t)~store;
    return 0;
}

int rl_n64_save_load(rl_n64 *m, const char *base)
{
    int loaded = 0;
    uint8_t blocked = m->cart.save_blocked;
    size_t bl = strlen(base);
    char *path = malloc(bl + SAVE_EXT_SPACE);
    uint8_t *buf = malloc(FLASH_LEN + 1);
    if (!path || !buf)
        m->cart.save_blocked = UINT8_MAX;
    for (unsigned i = 0; path && buf && i < sizeof stores / sizeof stores[0]; i++) {
        uint8_t store = stores[i].store;
        if (blocked & store)
            continue;
        snprintf(path, bl + SAVE_EXT_SPACE, "%s%s", base, stores[i].ext);
        FILE *f = rl_file_save_open(path);
        if (!f) {
            if (errno != ENOENT)
                m->cart.save_blocked |= store;
            continue;
        }
        size_t n = fread(buf, 1, FLASH_LEN + 1, f);
        bool bad = ferror(f) != 0;
        if (fclose(f) != 0 || bad || load_store(m, store, buf, n) != 0)
            m->cart.save_blocked |= store;
        else
            loaded++;
    }
    free(path);
    free(buf);
    m->cart.dirty &= (uint8_t)~m->cart.save_blocked;
    if (m->cart.save_blocked != blocked)
        rl_log(RL_LOG_WARN, "n64", "a save of %s could not be loaded; the file is kept as it is and this run does not save to it", base);
    int transfer = rl_n64_transfer_save(m, base, false);
    return m->cart.save_blocked || transfer < 0 ? -1 : loaded + transfer;
}

bool rl_n64_write_file(const char *path, const uint8_t *data, size_t len)
{
    return rl_file_save_complete(rl_file_save_write(path, data, len));
}

int rl_n64_save_write(rl_n64 *m, const char *base)
{
    int written = 0;
    size_t bl = strlen(base);
    char *path = malloc(bl + SAVE_EXT_SPACE);
    bool failed = !path;
    for (unsigned i = 0; path && i < sizeof stores / sizeof stores[0]; i++) {
        if (!(m->cart.dirty & stores[i].store))
            continue;
        size_t len;
        uint8_t clock[RL_N64_RTC_SAVE_SIZE];
        const uint8_t *data;
        if (stores[i].store == SAVE_RTC) {
            rl_n64_rtc_save_write(m, clock);
            data = clock;
            len = sizeof clock;
        } else {
            data = data_of(m, stores[i].store, &len);
        }
        snprintf(path, bl + SAVE_EXT_SPACE, "%s%s", base, stores[i].ext);
        if (!rl_n64_write_file(path, data, len)) {
            failed = true;
            continue;
        }
        m->cart.dirty &= (uint8_t)~stores[i].store;
        written++;
    }
    free(path);
    int transfer = rl_n64_transfer_save(m, base, true);
    return failed || transfer < 0 ? -1 : written + transfer;
}

int rl_n64_save_poll(rl_n64 *m, const char *base, uint64_t quiet)
{
    uint64_t changed = m->cart.dirty ? m->cart.changed : 0;
    bool transfer = rl_n64_transfer_save_dirty(m, &changed);
    uint64_t now = rl_n64_now(m);
    if ((!m->cart.dirty && !transfer) || now < changed || now - changed < quiet)
        return 0;
    int rc = rl_n64_save_write(m, base);
    return rc < 0 ? -1 : rc > 0 ? 1 : 0;
}

bool rl_n64_save_path(char *out, size_t size, const char *rom_path)
{
    return rl_file_save_path(out, size, rom_path, "");
}

static char g_cache_dir[4096], g_old_app_cache[4096], g_old_save_dir[4096];
static bool g_cache_write;

static bool cache_digest(const uint8_t *rom, size_t len, uint8_t header[0x40], char digest[65])
{
    if (!rom || len < 0x40)
        return false;
    unsigned swap;
    if (!memcmp(rom, "\x80\x37\x12\x40", 4))
        swap = 0;
    else if (!memcmp(rom, "\x37\x80\x40\x12", 4))
        swap = 1;
    else if (!memcmp(rom, "\x40\x12\x37\x80", 4))
        swap = 3;
    else
        return false;
    if (len & swap)
        return false;
    uint8_t *canonical = NULL;
    if (swap) {
        canonical = malloc(len);
        if (!canonical)
            return false;
        for (size_t i = 0; i < len; i++)
            canonical[i] = rom[i ^ swap];
        rom = canonical;
    }
    memcpy(header, rom, 0x40);
    rl_data_sha256(rom, len, digest);
    free(canonical);
    return true;
}

static bool recorded_digest_matches(const uint8_t *rom, size_t len, const rl_n64_rom_identity *identity)
{
    return rom && identity && rom == identity->rom && len == identity->len && len >= 0x40 &&
           !memcmp(rom, "\x80\x37\x12\x40", 4) && !memcmp(rom + 0x10, identity->header_crcs, 8) &&
           identity->sha256[64] == '\0' && strspn(identity->sha256, "0123456789abcdef") == 64;
}

void rl_n64_cache_init(const uint8_t *rom, size_t len, const char *save, const rl_n64_rom_identity *identity)
{
    g_cache_dir[0] = g_old_app_cache[0] = g_old_save_dir[0] = 0;
    g_cache_write = false;
    char user[4096];
    if (!rl_settings_local_user_dir(user, sizeof user, "relift")) {
        rl_log(RL_LOG_WARN, "n64", "graphics cache disabled: no per-user data directory");
        return;
    }
    uint8_t header[0x40];
    char computed[65];
    const char *digest = computed;
    if (recorded_digest_matches(rom, len, identity)) {
        memcpy(header, rom, sizeof header);
        digest = identity->sha256;
    } else if (!cache_digest(rom, len, header, computed)) {
        rl_log(RL_LOG_WARN, "n64", "graphics cache disabled: could not identify cartridge contents");
        return;
    }
    char id[32], crc[17];
    if (!rl_n64_game_id(header, sizeof header, id, sizeof id))
        snprintf(id, sizeof id, "n64-unknown");
    for (unsigned i = 0; i < 8; i++)
        snprintf(crc + 2 * i, 3, "%02x", (unsigned)header[0x10 + i]);
    int n = snprintf(g_cache_dir, sizeof g_cache_dir, "%s/%s-%s-%s/cache/", user, id, crc, digest);
    if (n < 0 || (size_t)n >= sizeof g_cache_dir) {
        g_cache_dir[0] = 0;
        rl_log(RL_LOG_WARN, "n64", "graphics cache disabled: per-user data path is too long");
        return;
    }
    g_cache_write = true;

    const char *app = rl_settings_app();
    if (app && rl_settings_user_dir(user, sizeof user, app)) {
        n = snprintf(g_old_app_cache, sizeof g_old_app_cache, "%s/cache/", user);
        if (n < 0 || (size_t)n >= sizeof g_old_app_cache)
            g_old_app_cache[0] = 0;
    }
    if (save && *save) {
        const char *slash = strrchr(save, '/');
#if defined(_WIN32)
        const char *back = strrchr(save, '\\');
        if (back && (!slash || back > slash))
            slash = back;
#endif
        if (!slash)
            memcpy(g_old_save_dir, "./", 3);
        else if ((size_t)(slash - save) + 1 < sizeof g_old_save_dir) {
            size_t prefix = (size_t)(slash - save) + 1;
            memcpy(g_old_save_dir, save, prefix);
            g_old_save_dir[prefix] = 0;
        }
    }
}

static bool cache_path(char *out, size_t size, const char *dir, const char *name)
{
    if (!*dir || !name || !*name || strpbrk(name, "/\\:") || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    int n = snprintf(out, size, "%s%s", dir, name);
    return n > 0 && (size_t)n < size;
}

bool rl_n64_cache_path(char *out, size_t size, const char *name)
{
    return cache_path(out, size, g_cache_dir, name);
}

bool rl_n64_cache_writable(void) { return g_cache_write; }

bool rl_n64_cache_store(const char *name, const uint8_t *data, size_t len)
{
    if (!g_cache_write)
        return false;
    char path[4096];
    bool named = cache_path(path, sizeof path, g_cache_dir, name);
    if (named && rl_n64_write_file(path, data, len))
        return true;
    g_cache_write = false;
    rl_log(RL_LOG_WARN, "n64", "graphics cache writes disabled: could not write %s", named ? path : g_cache_dir);
    return false;
}

uint8_t *rl_n64_cache_load(const char *name, size_t *len)
{
    *len = 0;
    char path[4096];
    if (!cache_path(path, sizeof path, g_cache_dir, name))
        return NULL;
    FILE *file = rl_file_save_open(path);
    bool legacy = !file && errno == ENOENT;
    if (legacy && cache_path(path, sizeof path, g_old_app_cache, name))
        file = rl_file_save_open(path);
    if (legacy && !file && cache_path(path, sizeof path, g_old_save_dir, name))
        file = rl_file_save_open(path);
    if (!file)
        return NULL;

    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    uint8_t *data = NULL;
    if (size >= 0 && (uintmax_t)size < SIZE_MAX && fseek(file, 0, SEEK_SET) == 0) {
        size_t n = (size_t)size;
        data = malloc(n + 1);
        if (data && fread(data, 1, n, file) == n) {
            data[n] = 0;
            *len = n;
        } else {
            free(data);
            data = NULL;
        }
    }
    fclose(file);
    if (legacy && data)
        rl_n64_cache_store(name, data, *len);
    return data;
}

void rl_n64_declare_settings(const char *const *picture)
{
    rl_settings_declare_runtime();
    rl_n64_pad_declare();
    rl_n64_pak_declare();
    rl_n64_rtc_declare();
    rl_n64_eeprom_declare();
    rl_n64_cart_declare();
    rl_n64_flash_declare();
    rl_n64_declare_picture(picture);
}
