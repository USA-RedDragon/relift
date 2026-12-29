/** @file cart_flash.h
 * @brief Host persistence for the separate MBC6 flash payload.
 */
#ifndef RELIFT_GB_CART_FLASH_H
#define RELIFT_GB_CART_FLASH_H

#include "core.h"

#include <relift/settings.h>

#include <errno.h>
#include <stdlib.h>

/** @brief Raw Rustyboi main array, hidden block and sector lock byte. */
enum { RL_GB_FLASH_BYTES = 0x100101, RL_GB_FLASH_PATH = 4096 };

typedef bool (*rl_gb_flash_import)(void *, const uint8_t *, size_t);
typedef bool (*rl_gb_flash_export)(void *, uint8_t *, size_t);

typedef struct rl_gb_flash_store {
    char path[RL_GB_FLASH_PATH];
    intptr_t lease;
    bool writable, pending;
} rl_gb_flash_store;

/** @brief Builds the shared save location for an unpatched cartridge hash. */
static inline bool rl_gb_flash_path(char path[RL_GB_FLASH_PATH], const char digest[65])
{
    char root[RL_GB_FLASH_PATH];
    if (!rl_settings_user_dir(root, sizeof root, "relift"))
        return false;
    int n = snprintf(path, RL_GB_FLASH_PATH, "%s/cartridges/gb/%s/mbc6.flash", root, digest);
    return n >= 0 && n < RL_GB_FLASH_PATH;
}

/** @brief Absent files leave the cartridge erased; reject invalid payloads before importing. */
static inline bool rl_gb_flash_read(const char *path, void *cart, rl_gb_flash_import import)
{
    FILE *file = rl_file_save_open(path);
    if (!file)
        return errno == ENOENT;
    uint8_t *bytes = malloc(RL_GB_FLASH_BYTES);
    bool ok = bytes && fread(bytes, 1, RL_GB_FLASH_BYTES, file) == RL_GB_FLASH_BYTES && fgetc(file) == EOF && !ferror(file);
    if (fclose(file) != 0)
        ok = false;
    if (ok)
        ok = import(cart, bytes, RL_GB_FLASH_BYTES);
    free(bytes);
    return ok;
}

/** @brief Start a session, retaining the last published flash even when write ownership is unavailable. */
static inline bool rl_gb_flash_open(rl_gb_flash_store *store, const char digest[65], void *cart,
                                   rl_gb_flash_import import)
{
    if (!digest)
        return true;
    if (!rl_gb_flash_path(store->path, digest)) {
        store->path[0] = 0;
        return false;
    }
#if defined(__wasi__)
    char token[128];
    int n = snprintf(token, sizeof token, "/work/.relift-flash-writers/%s", digest);
    bool writer = n >= 0 && (size_t)n < sizeof token && remove(token) == 0;
#else
    char anchor[RL_GB_FLASH_PATH + sizeof ".lock"];
    int n = snprintf(anchor, sizeof anchor, "%s.lock", store->path);
    if (n >= 0 && (size_t)n < sizeof anchor)
        store->lease = rl_file_save_try_lock(anchor);
    bool writer = store->lease != 0;
#endif
    bool ok = rl_gb_flash_read(store->path, cart, import);
    store->writable = ok && writer;
    return ok;
}

/** @brief Keep consumed notices pending until the complete payload is atomically published. */
static inline bool rl_gb_flash_flush(rl_gb_flash_store *store, bool dirty, void *cart, rl_gb_flash_export export)
{
    store->pending |= dirty;
    if (!store->pending)
        return true;
    if (!store->writable)
        return false;
    uint8_t *bytes = malloc(RL_GB_FLASH_BYTES);
    bool ok = bytes && export(cart, bytes, RL_GB_FLASH_BYTES) &&
              rl_file_save_complete(rl_file_save_write(store->path, bytes, RL_GB_FLASH_BYTES));
    free(bytes);
    if (ok)
        store->pending = false;
    return ok;
}

#endif
