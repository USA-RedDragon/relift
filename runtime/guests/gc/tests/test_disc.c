/**
 * @file test_disc.c
 * @brief The disc interface, as seen by the guest.
 */
#include "runner.h"
#include <unistd.h>
#include "gc.h"

#define DI 0xcc006000u

TEST(gc_di_missing_disc_finishes_with_device_error_not_tc)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, 4);
    rl_gc_write(m, DI, 4, 10);
    rl_gc_write(m, DI + 8, 4, 0xa8000040);
    rl_gc_write(m, DI + 20, 4, 0x4000);
    rl_gc_write(m, DI + 24, 4, 32);
    rl_gc_write(m, DI + 28, 4, 3);
    CHECK(!rl_gc_external(m));
    rl_gc_set_now(m, RL_GC_VI_FIELD);
    CHECK_EQ(rl_gc_read(m, DI, 4), 14);
    CHECK(rl_gc_external(m));
    rl_gc_write(m, DI, 4, 14);
    CHECK(!rl_gc_external(m));
    rl_gc_destroy(m);
}
#include <stdio.h>
#include <string.h>

static uint64_t command(rl_gc *m, uint32_t op, uint32_t offset, uint32_t n)
{
    rl_gc_write(m, DI, 4, 0x5e);
    rl_gc_write(m, DI + 8, 4, op);
    rl_gc_write(m, DI + 12, 4, offset >> 2);
    rl_gc_write(m, DI + 16, 4, n);
    rl_gc_write(m, DI + 20, 4, 0x80004000);
    rl_gc_write(m, DI + 24, 4, n);
    rl_gc_write(m, DI + 28, 4, n ? 3 : 1);
    uint64_t done = rl_gc_di_next(m);
    rl_gc_set_now(m, done);
    return done;
}

TEST(wii_partition_offsets_do_not_wrap_at_four_gib)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "wii-sparse-disc-XXXXXX"));
    snprintf(path, sizeof path, "%s/image.iso", dir);
    FILE *out = fopen(path, "wbx");
    CHECK(out);
    uint64_t offset = UINT64_C(0x100000004);
    CHECK_EQ(fseeko(out, offset, SEEK_SET), 0);
    CHECK_EQ(fputc(42, out), 42);
    CHECK_EQ(fclose(out), 0);
    rl_gc *m = rl_gc_create();
    bool mounted = m && rl_gc_mount_disc(m, path);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
    CHECK(mounted);
    uint8_t byte = 0;
    CHECK(rl_gc_disc_read(m, offset, &byte, 1));
    CHECK_EQ(byte, 42);
    offset = UINT64_MAX;
    CHECK(!rl_gc_disc_read(m, offset, &byte, 1));
    rl_gc_destroy(m);
}

TEST(gc_di_reads_charge_cold_blocks_but_prefetch_during_idle)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "gc-di-timing-XXXXXX"));
    snprintf(path, sizeof path, "%s/image.gcm", dir);
    FILE *out = fopen(path, "wbx");
    CHECK(out != NULL);
    CHECK_EQ(fseek(out, 0x400000, SEEK_SET), 0);
    CHECK_EQ(fputc(0, out), 0);
    CHECK_EQ(fclose(out), 0);
    rl_gc *m = rl_gc_create();
    CHECK(m && rl_gc_mount_disc(m, path));
    uint64_t cold = command(m, 0xa8000000, 32736, 64);
    uint64_t warm = command(m, 0xa8000000, 32768, 32);
    rl_gc_set_now(m, RL_GC_TB_HZ);
    uint64_t ahead = command(m, 0xa8000000, 131072, 32);
    uint64_t seek = command(m, 0xa8000000, 0x300000, 32);
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
    /* 600 us command + two full 32 KiB ECC blocks at ~2.1 MiB/s. */
    CHECK(cold >= 1229600 && cold <= 1229700);
    CHECK_EQ(warm - cold, 24338);
    CHECK_EQ(ahead - RL_GC_TB_HZ, 24338);
    CHECK(seek - ahead > RL_GC_TB_HZ * 35u / 1000);
}

TEST(gc_di_transfers_at_word_offsets_and_reports_errors)
{
    rl_gc *m = rl_gc_create();
    CHECK(m != NULL);
    uint8_t data[96] = "GCM0";
    memcpy(data + 36, "payload", 7);
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "gc-disc-test-XXXXXX"));
    snprintf(path, sizeof path, "%s/image.gcm", dir);
    FILE *out = fopen(path, "wbx");
    CHECK(out != NULL);
    CHECK_EQ(fwrite(data, 1, sizeof data, out), sizeof data);
    CHECK_EQ(fclose(out), 0);
    CHECK(rl_gc_mount_disc(m, path));
    uint8_t *buf = rl_gc_mem1(m) + 0x4000;
    command(m, 0x12000000, 0, 32);
    CHECK_EQ(buf[3], 2);
    CHECK_EQ(buf[8], 0x41);
    command(m, 0xa8000040, 4, 32);
    CHECK_EQ(memcmp(buf, data, 32), 0);
    command(m, 0xe401000a, 0, 0);
    CHECK_EQ(rl_gc_read(m, DI, 4), 26);
    command(m, 0xab000000, 36, 0);
    CHECK_EQ(rl_gc_read(m, DI, 4), 26);
    command(m, 0xa8000000, 36, 32);
    CHECK_EQ(memcmp(buf, data + 36, 32), 0);
    CHECK_EQ(rl_gc_read(m, DI + 20, 4), 0x4020);
    CHECK_EQ(rl_gc_read(m, DI + 24, 4), 0);
    command(m, 0xa8000000, 68, 32);
    CHECK_EQ(rl_gc_read(m, DI, 4), 14);
    CHECK_EQ(memcmp(buf, data + 36, 32), 0);
    command(m, 0xe0000000, 0, 0);
    CHECK_EQ(rl_gc_read(m, DI + 32, 4), 0x52100);
    command(m, 0xe0000000, 0, 0);
    CHECK_EQ(rl_gc_read(m, DI + 32, 4), 0);
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}
