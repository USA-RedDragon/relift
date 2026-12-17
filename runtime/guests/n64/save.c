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

#include <relift/settings.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EEPROM_SMALL = 512, EEPROM_LARGE = 2048, SRAM_LEN = 0x8000, FLASH_LEN = 0x20000 };

static const struct {
    uint8_t store;
    const char *ext;
/* coverage: n64/modes save.detect save.files */
} stores[] = {{SAVE_EEPROM, ".eep"}, {SAVE_SRAM, ".sra"}, {SAVE_FLASH, ".fla"}};

static uint8_t *data_of(rl_n64 *m, uint8_t store, size_t *len)
{
    switch (store) {
    case SAVE_EEPROM:
        *len = m->cart.eeprom_len;
        return m->cart.eeprom;
    case SAVE_SRAM:
        *len = SRAM_LEN;
        return m->cart.sram;
    default:
        *len = FLASH_LEN;
        return m->cart.flash;
    }
}

bool rl_n64_save_dirty(const rl_n64 *m) { return m->cart.dirty != 0; }

static int load_store(rl_n64 *m, uint8_t store, const uint8_t *data, size_t len)
{
    if (!data)
        return -1;
    if (store == SAVE_EEPROM) {
        if (len != EEPROM_SMALL && len != EEPROM_LARGE)
            return -1;
        memset(m->cart.eeprom, 0xFF, sizeof m->cart.eeprom);
        m->cart.eeprom_len = (uint32_t)len;
    } else if (len != (store == SAVE_SRAM ? SRAM_LEN : FLASH_LEN)) {
        return -1;
    }
    size_t n;
    memcpy(data_of(m, store, &n), data, len);
    if (store == SAVE_FLASH)
        m->cart.flash_armed = true;
    m->cart.dirty &= (uint8_t)~store;
    return 0;
}

int rl_n64_save_load(rl_n64 *m, const char *base)
{
    int loaded = 0;
    bool failed = false;
    size_t bl = strlen(base);
    char *path = malloc(bl + 5);
    uint8_t *buf = malloc(FLASH_LEN + 1);
    if (!path || !buf) {
        free(path);
        free(buf);
        return -1;
    }
    for (unsigned i = 0; i < sizeof stores / sizeof stores[0]; i++) {
        snprintf(path, bl + 5, "%s%s", base, stores[i].ext);
        FILE *f = rl_file_save_open(path);
        if (!f)
            continue;
        size_t n = fread(buf, 1, FLASH_LEN + 1, f);
        bool bad = ferror(f) != 0;
        fclose(f);
        if (bad || load_store(m, stores[i].store, buf, n) != 0)
            failed = true;
        else
            loaded++;
    }
    free(path);
    free(buf);
    return failed ? -1 : loaded;
}

bool rl_n64_write_file(const char *path, const uint8_t *data, size_t len)
{
    return rl_file_save_complete(rl_file_save_write(path, data, len));
}

int rl_n64_save_write(rl_n64 *m, const char *base)
{
    int written = 0;
    size_t bl = strlen(base);
    char *path = malloc(bl + 5);
    if (!path)
        return -1;
    for (unsigned i = 0; i < sizeof stores / sizeof stores[0]; i++) {
        if (!(m->cart.dirty & stores[i].store))
            continue;
        size_t len;
        const uint8_t *data = data_of(m, stores[i].store, &len);
        snprintf(path, bl + 5, "%s%s", base, stores[i].ext);
        if (!rl_n64_write_file(path, data, len)) {
            free(path);
            return -1;
        }
        m->cart.dirty &= (uint8_t)~stores[i].store;
        written++;
    }
    free(path);
    return written;
}

int rl_n64_save_poll(rl_n64 *m, const char *base, uint64_t quiet)
{
    if (!m->cart.dirty || rl_n64_now(m) < m->cart.changed + quiet)
        return 0;
    int rc = rl_n64_save_write(m, base);
    return rc < 0 ? -1 : rc > 0 ? 1 : 0;
}

bool rl_n64_save_path(char *out, size_t size, const char *rom_path)
{
    return rl_file_save_path(out, size, rom_path, "");
}

static char g_cache_dir[4096];

void rl_n64_set_cache_dir(const char *dir) { snprintf(g_cache_dir, sizeof g_cache_dir, "%s", dir ? dir : ""); }

bool rl_n64_cache_path(char *out, size_t size, const char *name)
{
    char dir[4096];
    int n;
    if (rl_settings_app() && rl_settings_user_dir(dir, sizeof dir, rl_settings_app()))
        n = snprintf(out, size, "%s/cache/%s", dir, name);
    else if (g_cache_dir[0])
        n = snprintf(out, size, "%s/%s", g_cache_dir, name);
    else
        return false;
    return n > 0 && (size_t)n < size;
}

void rl_n64_declare_settings(const char *const *picture)
{
    rl_settings_declare_runtime();
    rl_n64_declare_picture(picture);
}
