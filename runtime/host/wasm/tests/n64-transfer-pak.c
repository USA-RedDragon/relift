#include "n64.h"
#include "n64_int.h"
#include <assert.h>
#include <relift/settings.h>
#include <stdio.h>
#include <string.h>

enum {
    SI_DRAM = 0x04800000u,
    SI_PIF_RD = 0x04800004u,
    SI_PIF_WR = 0x04800010u,
    SI_STATUS = 0x04800018u,
    PIF_RAM = 0x1FC007C0u,
    BLOCK = 0x1000,
    REPLY = 0x2000,
};

typedef struct mach {
    rl_sched *s;
    rl_sched_cpu *k;
    rl_n64 *m;
    uint8_t rom[0x2000];
} mach;

static void mach_new(mach *t)
{
    memset(t->rom, 0, sizeof t->rom);
    t->s = rl_sched_create(NULL);
    t->k = rl_sched_add_cpu(t->s, 1);
    t->m = rl_n64_create(t->rom, sizeof t->rom);
    rl_n64_attach(t->m, t->s, t->k);
    rl_n64_mi_lower(t->m, RL_N64_IRQ_ALL);
    rl_n64_write(t->m, 0x0430000Cu, 4, 0x8u);
}

static void mach_free(mach *t)
{
    rl_n64_destroy(t->m);
    rl_sched_destroy(t->s);
}

static void advance(mach *t, uint64_t n)
{
    rl_sched_stall(t->k, n);
    rl_sched_run(t->k);
}

/** @brief Sends the 64-byte block through an SI DMA to the PIF and waits for it. */
static void send_block(mach *t, const uint8_t *block)
{
    rl_n64_rdram_put(t->m, BLOCK, block, 64);
    rl_n64_write(t->m, SI_DRAM, 4, BLOCK);
    rl_n64_write(t->m, SI_PIF_WR, 4, PIF_RAM);
    advance(t, 4065u * 3u / 2u);
    rl_n64_write(t->m, SI_STATUS, 4, 0);
}

/** @brief Reads the PIF back through an SI DMA into REPLY and waits for it; returns the cycles waited. */
static uint64_t read_block(mach *t, uint8_t *out)
{
    rl_n64_write(t->m, SI_DRAM, 4, REPLY);
    rl_n64_write(t->m, SI_PIF_RD, 4, PIF_RAM);
    uint64_t waited = 0;
    while (rl_n64_irq_pending(t->m) == 0 && waited < 1000000) {
        advance(t, 1);
        waited++;
    }
    rl_n64_write(t->m, SI_STATUS, 4, 0);
    rl_n64_rdram_get(t->m, REPLY, out, 64);
    return waited;
}

static void block_new(uint8_t *b)
{
    memset(b, 0xFF, 64);
}

static uint8_t transfer_crc(const uint8_t *data, unsigned len)
{
    uint8_t crc = 0;
    for (unsigned i = 0; i < len; ++i) {
        crc ^= data[i];
        for (unsigned b = 0; b < 8; ++b)
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80u) ? 0x85u : 0u));
    }
    return crc;
}

static void transfer_exchange(mach *t, const uint8_t *tx, unsigned nt, uint8_t *rx, unsigned nr)
{
    uint8_t b[64];
    block_new(b);
    b[0] = (uint8_t)nt;
    b[1] = (uint8_t)nr;
    memcpy(b + 2, tx, nt);
    b[2 + nt + nr] = 0xFE;
    b[63] = 1;
    send_block(t, b);
    assert(read_block(t, b) < 1000000);
    assert(b[1] == nr);
    memcpy(rx, b + 2 + nt, nr);
}

static void transfer_write(mach *t, uint16_t encoded, uint8_t value, bool ramp)
{
    uint8_t tx[35] = {3, (uint8_t)(encoded >> 8), (uint8_t)encoded}, rx = 0;
    for (unsigned i = 0; i < 32; ++i)
        tx[i + 3] = (uint8_t)(value + (ramp ? i : 0));
    transfer_exchange(t, tx, sizeof tx, &rx, 1);
    assert(rx == transfer_crc(tx + 3, 32));
}

static void transfer_read(mach *t, uint16_t encoded, uint8_t rx[33])
{
    const uint8_t tx[] = {2, (uint8_t)(encoded >> 8), (uint8_t)encoded};
    transfer_exchange(t, tx, sizeof tx, rx, 33);
    assert(rx[32] == transfer_crc(rx, 32));
}
int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    FILE *input = fopen(argv[1], "rb");
    assert(input);
    uint8_t header[0x150];
    assert(fread(header, 1, sizeof header, input) == sizeof header);
    assert(fseek(input, 0, SEEK_END) == 0);
    const long bytes = ftell(input);
    assert(bytes == (2L << header[0x148]) * 0x4000L);
    assert(fclose(input) == 0);
    printf("N64_WASI_TPAK_IMAGE %02x %ld\n", (unsigned)header[0x147], bytes);
    mach t;
    mach_new(&t);
    rl_n64_pad_use_ports(t.m, true);
    assert(rl_settings_set("n64.p1.transfer_rom", argv[1]) == RL_SETTING_OK);
    assert(rl_settings_set("n64.p1.pak", "transfer") == RL_SETTING_OK);
    rl_n64_pad_refresh(t.m);
    const uint8_t info[] = {0};
    uint8_t out[33];
    transfer_exchange(&t, info, 1, out, 3);
    assert((out[2] & 1u) == 1u);
    transfer_write(&t, 0x8001, 0x84, false);
    transfer_write(&t, 0xB010, 1, false);
    transfer_read(&t, 0xB010, out);
    printf("N64_WASI_TPAK_STATUS %02x\n", (unsigned)out[0]);
    transfer_write(&t, 0xA00C, 0, false);
    transfer_write(&t, 0xE016, 3, false);
    transfer_write(&t, 0xA00C, 1, false);
    transfer_read(&t, 0xC01B, out);
    printf("N64_WASI_TPAK_BANK %02x\n", (unsigned)out[0]);
    fflush(stdout);
    mach_free(&t);
    return out[0] == 3 ? 0 : 1;
}
