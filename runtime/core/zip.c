/**
 * @file zip.c
 * @brief A small zip writer (zip.h): stored entries (no compression), the CRC-32 of each, a central directory. For
 * the few files a player saves to share (a pipeline list and its report), so no compression library is needed.
 */
#include "zip.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t crc_table[256];

static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}

uint32_t rl_zip_crc32(const uint8_t *p, size_t n)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, crc_init);
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++)
        c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void le16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void le32(uint8_t *p, uint32_t v)
{
    le16(p, v);
    le16(p + 2, v >> 16);
}

bool rl_zip_write(const char *path, const rl_zip_entry *e, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    uint32_t *offs = calloc(n ? n : 1, sizeof *offs), *crcs = calloc(n ? n : 1, sizeof *crcs);
    bool ok = offs && crcs;
    uint32_t at = 0;
    for (size_t i = 0; ok && i < n; i++) {
        size_t nl = strlen(e[i].name);
        if (e[i].size > 0xFFFFFFF0u || nl > 0xFFFF || (uint64_t)at + 30 + nl + e[i].size > 0xFFFFFFF0u) {
            ok = false;
            break;
        }
        crcs[i] = rl_zip_crc32(e[i].data, e[i].size);
        offs[i] = at;
        uint8_t h[30] = { 0 };
        le32(h, 0x04034b50u);
        le16(h + 4, 20);
        le16(h + 8, 0);
        le32(h + 14, crcs[i]);
        le32(h + 18, (uint32_t)e[i].size);
        le32(h + 22, (uint32_t)e[i].size);
        le16(h + 26, (uint32_t)nl);
        ok = fwrite(h, 1, 30, f) == 30 && fwrite(e[i].name, 1, nl, f) == nl &&
             (!e[i].size || fwrite(e[i].data, 1, e[i].size, f) == e[i].size);
        at += (uint32_t)(30 + nl + e[i].size);
    }
    uint32_t dir = at, dir_size = 0;
    for (size_t i = 0; ok && i < n; i++) {
        size_t nl = strlen(e[i].name);
        uint8_t h[46] = { 0 };
        le32(h, 0x02014b50u);
        le16(h + 4, 20);
        le16(h + 6, 20);
        le32(h + 16, crcs[i]);
        le32(h + 20, (uint32_t)e[i].size);
        le32(h + 24, (uint32_t)e[i].size);
        le16(h + 28, (uint32_t)nl);
        le32(h + 42, offs[i]);
        ok = fwrite(h, 1, 46, f) == 46 && fwrite(e[i].name, 1, nl, f) == nl;
        dir_size += (uint32_t)(46 + nl);
    }
    if (ok) {
        uint8_t end[22] = { 0 };
        le32(end, 0x06054b50u);
        le16(end + 8, (uint32_t)n);
        le16(end + 10, (uint32_t)n);
        le32(end + 12, dir_size);
        le32(end + 16, dir);
        ok = fwrite(end, 1, 22, f) == 22;
    }
    if (fclose(f) != 0)
        ok = false;
    free(offs);
    free(crcs);
    if (!ok)
        remove(path);
    return ok;
}
