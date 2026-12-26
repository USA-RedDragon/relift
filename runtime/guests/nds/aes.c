/**
 * @file aes.c
 * @brief The DSi's AES engine on the ARM7 (0x04004400 to 0x040044FF, open while SCFG_EXT7 bit 17 is set), without any
 * cryptography. relift reads only decrypted inputs, so the eMMC image is plaintext already; the one use of the engine
 * relift supports is the one the eMMC's sectors go through: an AES-CTR operation with key slot 3 on data of the eMMC,
 * which here hands every 16-byte block from AES_WRFIFO to AES_RDFIFO unchanged. AES_CNT, AES_BLKCNT, both FIFOs with
 * their counts, flushes and NDMA start modes 0Ah and 0Bh, the end of the transfer and its interrupt (IF2 bit 12) work
 * for that use.
 *
 * There is no cipher, no key schedule and no key: the writes to AES_KEY0 to AES_KEY3 (normal key, KEY_X and KEY_Y),
 * AES_IV and AES_MAC are accepted and dropped, and nothing tries to decrypt anything. Every other use stops the
 * machine with a stop report that names AES_CNT, the key slot and the mode: an AES-CCM operation (decrypt or encrypt,
 * with its MAC), an AES-CTR operation with key slot 0, 1 or 2 (modcrypt, DSiWare and the other keys), and a key slot 3
 * operation while the SD/MMC host's eMMC port is not selected. Only direct ARM7 NDMA transfers from the eMMC storage
 * FIFO32 are accepted. CPU copies and transfers from RAM carry no provenance and stop even with that port selected.
 *
 * Fresh C from GBATEK ("DSi AES I/O Ports").
 */
#include "nds_int.h"

#include <stdio.h>
#include <string.h>

enum {
    CNT_CONFIG = 0x7C1FF000u,
    CNT_WFLUSH = 1u << 10,
    CNT_RFLUSH = 1u << 11,
    CNT_KEYSEL = 1u << 24,
    CNT_IRQ = 1u << 30,
    CNT_START = 1u << 31,
    FIFO = 16,
};

void nds_aes_reset(rl_nds *m) { memset(&m->dd.aes, 0, sizeof m->dd.aes); }

static unsigned in_words(const nds_aes *a) { return 16u - 4u * ((a->cnt >> 12) & 3u); }
static unsigned out_words(const nds_aes *a) { return 4u * (((a->cnt >> 14) & 3u) + 1u); }

static void requests(rl_nds *m, uint64_t t)
{
    nds_aes *a = &m->dd.aes;
    if ((a->cnt & CNT_START) && FIFO - a->wr_n >= in_words(a))
        nds_ndma_start(m, RL_NDS_ARM7, NDS_NDMA_AES_IN, t);
    if (a->rd_n >= out_words(a))
        nds_ndma_start(m, RL_NDS_ARM7, NDS_NDMA_AES_OUT, t);
}

/** @brief Hands whole 16-byte blocks from AES_WRFIFO to AES_RDFIFO unchanged (the eMMC image is plaintext); ends the transfer after its last block. */
static void pass(rl_nds *m, uint64_t t)
{
    nds_aes *a = &m->dd.aes;
    while ((a->cnt & CNT_START) && a->left && a->wr_n >= 4 && a->rd_n <= FIFO - 4) {
        for (unsigned i = 0; i < 4; i++) {
            a->rd[(a->rd_head + a->rd_n++) % FIFO] = a->wr[a->wr_head];
            a->wr_head = (uint8_t)((a->wr_head + 1) % FIFO);
            a->wr_n--;
        }
        a->left -= 4;
    }
    if ((a->cnt & CNT_START) && !a->left) {
        a->cnt &= ~CNT_START;
        if (a->cnt & CNT_IRQ)
            nds_irq2_set(m, NDS_IE2_AES, t);
    }
    requests(m, t);
}

static void refuse(rl_nds *m, const char *what)
{
    nds_aes *a = &m->dd.aes;
    static const char *const modes[] = {"AES-CCM decrypt", "AES-CCM encrypt", "AES-CTR", "AES-CTR"};
    char why[256];
    snprintf(why, sizeof why,
             "AES_CNT (0x04004400 = 0x%08X) starts %s with key slot %u%s: relift has no AES cipher and keeps no keys; it only "
             "passes key slot 3 AES-CTR data of the decrypted eMMC image through",
             (unsigned)a->cnt, modes[(a->cnt >> 28) & 3u], a->slot, what);
    a->cnt &= ~CNT_START;
    nds_stop(m, why);
}

/** @brief A start (AES_CNT bit 31 from 0 to 1): the key slot 3 pass-through on eMMC data, or a stop. */
static void start(rl_nds *m, uint64_t t)
{
    nds_aes *a = &m->dd.aes;
    unsigned mode = (a->cnt >> 28) & 3u;
    if (mode < 2) {
        refuse(m, "");
        return;
    }
    if (a->slot != 3) {
        refuse(m, "");
        return;
    }
    if (!nds_sdmmc_on_emmc(m)) {
        refuse(m, " while the SD/MMC host's eMMC port is not selected (data not from the eMMC)");
        return;
    }
    a->left = (a->blkcnt >> 16) * 4u;
    pass(m, t);
}

void nds_aes_poke(rl_nds *m, uint64_t t) { requests(m, t); }

/**
 * coverage: nds/dsi aes.cnt.fifo aes.cnt.key aes.cnt.mode aes.cnt.irq aes.blkcnt aes.wrfifo aes.rdfifo aes.ndma
 * coverage: nds/dsi aes.emmc
 * coverage: nds/registers arm7:0x04004400 arm7:0x04004404 arm7:0x04004408 arm7:0x0400440C
 */
uint32_t nds_aes_read(rl_nds *m, uint32_t off, uint64_t now, bool peek)
{
    nds_aes *a = &m->dd.aes;
    if (off == 0x4400)
        return (a->cnt & (CNT_CONFIG | CNT_START)) | a->wr_n | (uint32_t)a->rd_n << 5;
    if (off != 0x440C || !a->rd_n)
        return 0;
    uint32_t v = a->rd[a->rd_head];
    if (peek)
        return v;
    a->rd_head = (uint8_t)((a->rd_head + 1) % FIFO);
    a->rd_n--;
    pass(m, now);
    return v;
}

void nds_aes_write(rl_nds *m, uint32_t off, uint32_t v, uint32_t mask, uint64_t now)
{
    nds_aes *a = &m->dd.aes;
    switch (off) {
    case 0x4400: {
        uint32_t was = a->cnt;
        a->cnt = (a->cnt & ~(mask & CNT_CONFIG)) | (v & mask & CNT_CONFIG);
        if (v & mask & CNT_WFLUSH)
            a->wr_n = a->wr_head = 0;
        if (v & mask & CNT_RFLUSH)
            a->rd_n = a->rd_head = 0;
        if (v & mask & CNT_KEYSEL)
            a->slot = (uint8_t)((a->cnt >> 26) & 3u);
        if (mask & CNT_START) {
            if (!(v & CNT_START)) {
                a->cnt &= ~CNT_START;
                a->left = 0;
            } else if (!(was & CNT_START)) {
                a->cnt |= CNT_START;
                start(m, now);
                return;
            }
        }
        requests(m, now);
        return;
    }
    case 0x4404:
        a->blkcnt = (a->blkcnt & ~mask) | (v & mask);
        return;
    case 0x4408:
        if (!m->dd.sd.forwarding || !nds_sdmmc_on_emmc(m)) {
            refuse(m, " without a direct eMMC FIFO transfer");
            return;
        }
        if (a->wr_n < FIFO)
            a->wr[(a->wr_head + a->wr_n++) % FIFO] = v;
        pass(m, now);
        return;
    default:
        return;
    }
}
