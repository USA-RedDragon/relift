/**
 * @file vbsave.c
 * @brief The Virtual Boy save file: load and atomic store of the cartridge
 * RAM (see vbsave.h).
 */
#include "vbsave.h"

#include <stdio.h>
#include <string.h>

int rl_vb_save_load(rl_vb *h, const char *path)
{
    FILE *f = rl_file_save_open(path);
    if (!f)
        return 1;
    static uint8_t buf[VB_SRAM_SIZE + 1u];
    size_t n = fread(buf, 1, sizeof buf, f);
    bool bad = ferror(f) || n != VB_SRAM_SIZE;
    fclose(f);
    if (bad)
        return -1;
    memcpy(h->mem + VB_SRAM, buf, VB_SRAM_SIZE);
    h->sram_loaded = true;
    h->sram_saved = h->sram_writes;
    return 0;
}

static bool all_zero(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (p[i])
            return false;
    return true;
}

int rl_vb_save_store(rl_vb *h, const char *path)
{
    if (h->sram_writes == h->sram_saved)
        return 1;
    const uint8_t *ram = h->mem + VB_SRAM;
    if (!h->sram_loaded && all_zero(ram, VB_SRAM_SIZE)) {
        h->sram_saved = h->sram_writes;
        return 1;
    }
    if (!rl_file_save_complete(rl_file_save_write(path, ram, VB_SRAM_SIZE)))
        return -1;
    h->sram_loaded = true;
    h->sram_saved = h->sram_writes;
    return 0;
}
