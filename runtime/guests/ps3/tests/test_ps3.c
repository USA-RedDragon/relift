/**
 * @file test_ps3.c
 * @brief The PS3 layer's pieces that need no lifted program: the SPU image
 * hash against relift-ps3's spu::content_hash, the sysPrxForUser FNIDs
 * against their names, and the dev_hdd0 folder's open, write, seek, size,
 * read and close, and the reservation granule shared by lwarx and stwcx.
 * with the SPUs' getllar and putllc.
 */
#include "ps3.h"
#include "ppc.h"
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

TEST(ps3_the_spu_hash_is_fnv1a_64)
{
    CHECK_EQ(rl_ps3_spu_hash((const uint8_t *)"", 0), 0xCBF29CE484222325ull);
    CHECK_EQ(rl_ps3_spu_hash((const uint8_t *)"a", 1), 0xAF63DC4C8601EC8Cull);
}

TEST(ps3_imports_are_named_by_fnid)
{
    CHECK(!strcmp(rl_ps3_import_name(0xe6f2c1e7u), "sys_process_exit"));
    CHECK(!strcmp(rl_ps3_import_name(0xebe5f72fu), "sys_spu_image_import"));
    CHECK(rl_ps3_import_name(0x12345678u) == NULL);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

TEST(ps3_the_miss_hook_answers_only_the_import_window)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    CHECK(rl_ps3_mem_init());
    CHECK(rl_ps3_map(0x10000, 0x1000));
    uint32_t param = 0x10000, stub = 0x10100, nids = 0x10200, slots = 0x10300, name = 0x10400;
    rl_ps3_st32(param + 24, stub);
    rl_ps3_st32(param + 28, stub + 0x2C);
    rl_ps3_mem()[stub] = 0x2C;
    rl_ps3_st32(stub + 4, 2);
    rl_ps3_st32(stub + 16, name);
    rl_ps3_st32(stub + 20, nids);
    rl_ps3_st32(stub + 24, slots);
    memcpy(rl_ps3_mem() + name, "sysPrxForUser", 14);
    rl_ps3_st32(nids, 0xe6f2c1e7u);
    rl_ps3_st32(nids + 4, 0x12345678u);
    uint8_t elf[64 + 56] = {0x7f, 'E', 'L', 'F', 2, 2};
    elf[39] = 64;
    elf[57] = 1;
    put32(elf + 64, 0x60000002u);
    put32(elf + 64 + 20, param);
    CHECK(rl_ps3_bind_imports(elf, sizeof elf));
    uint32_t code0 = RL_PS3_IMPORT_BASE + 16;
    CHECK_EQ(rl_ps3_ld32(slots), RL_PS3_IMPORT_BASE);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_IMPORT_BASE), code0);
    CHECK_EQ(rl_ps3_ld32(slots + 4), RL_PS3_IMPORT_BASE + 8);
    CHECK(rl_ps3_miss(NULL, code0) != NULL);
    CHECK(rl_ps3_miss(NULL, code0 + 4) != NULL);
    CHECK_EQ(rl_ps3_import_at(code0 + 4)->nid, 0x12345678u);
    CHECK(rl_ps3_miss(NULL, code0 + 8) == NULL);
    CHECK(rl_ps3_miss(NULL, code0 + 2) == NULL);
    CHECK(rl_ps3_miss(NULL, RL_PS3_IMPORT_BASE) == NULL);
    CHECK(rl_ps3_miss(NULL, 0x1a7ac) == NULL);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)(v >> 32));
    put32(p + 4, (uint32_t)v);
}

/** @brief Runs LV2 system call n through the trap hook; gives r3, or 0xFFFFFFFF when the hook did not return. */
static uint32_t sc(rl_ctx *c, uint64_t n, uint64_t a0, uint64_t a1, uint64_t a2)
{
    c->r[11] = n;
    c->r[3] = a0;
    c->r[4] = a1;
    c->r[5] = a2;
    if (rl_ps3_trap(c, rl_ps3_mem(), RL_PPC_TRAP_SC, 0x44000002u) != RL_OK)
        return 0xFFFFFFFFu;
    return (uint32_t)c->r[3];
}

TEST(ps3_user_memory_comes_from_its_own_region)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    CHECK(rl_ps3_mem_init());
    static uint8_t elf[64 + 2 * 56 + 4];
    memset(elf, 0, sizeof elf);
    memcpy(elf, "\x7f" "ELF\x02\x02", 6);
    elf[19] = 21;
    elf[39] = 64;
    elf[55] = 56;
    elf[57] = 2;
    put64(elf + 24, 0x10000);
    const uint64_t va[2] = {0x10000, 0x10000000}, msz[2] = {0x1000, 0x20000};
    for (int i = 0; i < 2; i++) {
        uint8_t *ph = elf + 64 + 56 * i;
        put32(ph, 1);
        put32(ph + 4, i ? 6 : 5);
        put64(ph + 8, 64 + 2 * 56);
        put64(ph + 16, va[i]);
        put64(ph + 32, 4);
        put64(ph + 40, msz[i]);
    }
    uint64_t lo = 0, hi = 0;
    uint32_t desc = 0;
    rl_ps3_memory_reset();
    CHECK(rl_ps3_load(elf, sizeof elf, &lo, &hi, &desc));
    CHECK(rl_ps3_loaded(0x10000000, 1));
    CHECK(rl_ps3_map(0x20000, 0x1000));
    rl_ctx c;
    memset(&c, 0, sizeof c);
    uint32_t out = 0x20000, prev_end = RL_PS3_USER_BASE, used = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t size = i & 1 ? 0x123456 : 0x4000000;
        uint64_t flags = i & 1 ? 0x400 : 0x200;
        CHECK_EQ(sc(&c, 348, size, flags, out), RL_PS3_OK);
        uint32_t at = rl_ps3_ld32(out);
        uint64_t align = flags & 0x400 ? 0x100000 : 0x10000, n = (size + align - 1) & ~(align - 1);
        CHECK(at >= prev_end);
        CHECK_EQ(at % align, 0u);
        CHECK(!rl_ps3_loaded(at, n));
        CHECK(!rl_ps3_reserved(at, n));
        CHECK(at + n <= RL_PS3_USER_BASE + RL_PS3_USER_MEMORY);
        rl_ps3_mem()[at] = 0xA5;
        rl_ps3_mem()[at + n - 1] = 0x5A;
        prev_end = (uint32_t)(at + n);
        used = prev_end - RL_PS3_USER_BASE;
    }
    CHECK_EQ(rl_ps3_ld32(0x10000000), 0u);
    CHECK_EQ(sc(&c, 352, out, 0, 0), RL_PS3_OK);
    CHECK_EQ(rl_ps3_ld32(out), RL_PS3_USER_MEMORY);
    CHECK_EQ(rl_ps3_ld32(out + 4), RL_PS3_USER_MEMORY - used);
    rl_ps3_st32(out, 0xDEADBEEFu);
    CHECK_EQ(sc(&c, 348, RL_PS3_USER_MEMORY, 0x200, out), RL_PS3_ENOMEM);
    CHECK_EQ(rl_ps3_ld32(out), 0xDEADBEEFu);
    CHECK_EQ(sc(&c, 348, 0, 0x200, out), RL_PS3_EINVAL);
    CHECK_EQ(sc(&c, 348, RL_PS3_USER_MEMORY - used, 0x200, out), RL_PS3_OK);
    CHECK_EQ(sc(&c, 348, 0x10000, 0x200, out), RL_PS3_ENOMEM);
    CHECK_EQ(sc(&c, 352, out, 0, 0), RL_PS3_OK);
    CHECK_EQ(rl_ps3_ld32(out + 4), 0u);
    CHECK(rl_ps3_reserved(RL_PS3_IMPORT_BASE, 1));
    CHECK(rl_ps3_reserved(RL_PS3_IMPORT_BASE + RL_PS3_IMPORT_SIZE - 1, 1));
    CHECK(!rl_ps3_reserved(RL_PS3_IMPORT_BASE + RL_PS3_IMPORT_SIZE, 1));
    CHECK(!rl_ps3_reserved(RL_PS3_IMPORT_BASE - 1, 1));
    CHECK(RL_PS3_USER_BASE + RL_PS3_USER_MEMORY <= RL_PS3_IMPORT_BASE);
    rl_ps3_memory_reset();
}

TEST(ps3_the_hdd_folder_reads_back_what_was_written)
{
    char root[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(root, sizeof root, "%s", tmp && *tmp ? tmp : ".");
    char dir[600];
    snprintf(dir, sizeof dir, "%s/dev_hdd0", root);
    CHECK(rl_ps3_fs_init(root));
    uint32_t fd = 0;
    CHECK_EQ(rl_ps3_fs_open("/dev_hdd0/../x", 0x241u, &fd), RL_PS3_ENOENT);
    CHECK_EQ(rl_ps3_fs_open("/dev_usb/x", 0x241u, &fd), RL_PS3_ENOENT);
    CHECK_EQ(rl_ps3_fs_open("/dev_bdvd/x", 0u, &fd), RL_PS3_ENOENT);
    CHECK(rl_ps3_fs_mount_bdvd(root));
    CHECK_EQ(rl_ps3_fs_open("/dev_bdvd/x", 0x241u, &fd), RL_PS3_EINVAL);
    CHECK_EQ(rl_ps3_fs_open("/dev_bdvd/../x", 0u, &fd), RL_PS3_ENOENT);
    CHECK_EQ(rl_ps3_fs_open("/dev_bdvdx/x", 0u, &fd), RL_PS3_ENOENT);
    FILE *probe = fopen(dir, "rb");
    if (!probe) {
        CHECK(rl_ps3_fs_shutdown());
        return;
    }
    fclose(probe);
    CHECK_EQ(rl_ps3_fs_open("/dev_hdd0/ps3_test.txt", 0x242u, &fd), RL_PS3_OK);
    uint64_t n = 0, size = 0, pos = 0;
    CHECK_EQ(rl_ps3_fs_write(fd, "hello", 5, &n), RL_PS3_OK);
    CHECK_EQ(n, 5u);
    CHECK_EQ(rl_ps3_fs_size(fd, &size), RL_PS3_OK);
    CHECK_EQ(size, 5u);
    CHECK_EQ(rl_ps3_fs_lseek(fd, 1, 0, &pos), RL_PS3_OK);
    char buf[8] = {0};
    CHECK_EQ(rl_ps3_fs_read(fd, buf, 4, &n), RL_PS3_OK);
    CHECK(!strcmp(buf, "ello"));
    CHECK_EQ(rl_ps3_fs_close(fd), RL_PS3_OK);
    CHECK_EQ(rl_ps3_fs_close(fd), RL_PS3_EBADF);
    char path[700];
    snprintf(path, sizeof path, "%s/ps3_test.txt", dir);
    remove(path);
    CHECK(rl_ps3_fs_shutdown());
}

#define LINE_EA 0x20000u

static uint8_t g_resv_mem[0x40000] __attribute__((aligned(128)));

TEST(ps3_a_ppu_store_loses_an_spu_line_reservation_and_back)
{
    uint32_t gens[RL_PS3_LINE / 16u];
    uint8_t seen[RL_PS3_LINE], next[RL_PS3_LINE];
    uint8_t *line = g_resv_mem + LINE_EA;
    rl_excl m = {0};

    memset(line, 0, RL_PS3_LINE);
    rl_ps3_resv_snapshot(LINE_EA, gens);
    memcpy(seen, line, RL_PS3_LINE);
    memset(next, 0x11, sizeof next);
    rl_ldx(&m, g_resv_mem, LINE_EA + 0x70, 4, 1);
    CHECK_EQ(rl_stx(&m, g_resv_mem, LINE_EA + 0x70, 4, 0, 1), 0u);
    CHECK(!rl_ps3_resv_commit(LINE_EA, gens, seen, line, next));
    CHECK_EQ(line[0], 0);

    rl_ps3_resv_snapshot(LINE_EA, gens);
    memcpy(seen, line, RL_PS3_LINE);
    rl_ldx(&m, g_resv_mem, LINE_EA + 0x40, 8, 1);
    CHECK(rl_ps3_resv_commit(LINE_EA, gens, seen, line, next));
    CHECK_EQ(line[0x7F], 0x11);
    CHECK_EQ(rl_stx(&m, g_resv_mem, LINE_EA + 0x40, 8, 5, 1), 1u);

    rl_ps3_resv_snapshot(LINE_EA, gens);
    memcpy(seen, line, RL_PS3_LINE);
    rl_ps3_resv_touch(LINE_EA + 0x7F, 1);
    CHECK(!rl_ps3_resv_commit(LINE_EA, gens, seen, line, next));

    rl_ps3_resv_snapshot(LINE_EA, gens);
    memcpy(seen, line, RL_PS3_LINE);
    rl_ps3_resv_touch(LINE_EA + RL_PS3_LINE, 16);
    CHECK(rl_ps3_resv_commit(LINE_EA, gens, seen, line, next));
}

#define CONTEND_ITERS 20000u
#define CONTEND_THREADS 6u

static void contend_body(struct rl_thread *t)
{
    uintptr_t who = (uintptr_t)t->guest;
    uint8_t *line = g_resv_mem + LINE_EA;
    for (unsigned n = 0; n < CONTEND_ITERS; n++) {
        if (who & 1u) {
            rl_excl m = {0};
            uint32_t v;
            do
                v = (uint32_t)rl_ldx(&m, g_resv_mem, LINE_EA + 4, 4, 1);
            while (rl_stx(&m, g_resv_mem, LINE_EA + 4, 4, v + 1u, 1));
        } else {
            uint32_t gens[RL_PS3_LINE / 16u];
            uint8_t seen[RL_PS3_LINE], next[RL_PS3_LINE];
            do {
                rl_ps3_resv_snapshot(LINE_EA, gens);
                for (unsigned i = 0; i < RL_PS3_LINE; i += 8) {
                    uint64_t x = __atomic_load_n((uint64_t *)(void *)(line + i), __ATOMIC_RELAXED);
                    memcpy(seen + i, &x, 8);
                }
                memcpy(next, seen, sizeof next);
                uint32_t v;
                memcpy(&v, next + 4, 4);
                v++;
                memcpy(next + 4, &v, 4);
            } while (!rl_ps3_resv_commit(LINE_EA, gens, seen, line, next));
        }
    }
}

TEST(ps3_ppu_and_spu_increments_of_one_line_lose_nothing_under_contention)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    struct rl_thread *th[CONTEND_THREADS];
    memset(g_resv_mem + LINE_EA, 0, RL_PS3_LINE);
    for (uintptr_t i = 0; i < CONTEND_THREADS; i++) {
        th[i] = rl_thread_alloc();
        CHECK(th[i] != NULL);
        th[i]->guest = (void *)i;
        CHECK_EQ(rl_thread_spawn(th[i], contend_body), 0);
    }
    for (unsigned i = 0; i < CONTEND_THREADS; i++) {
        rl_thread_join(th[i]);
        rl_thread_free(th[i]);
    }
    uint32_t v;
    memcpy(&v, g_resv_mem + LINE_EA + 4, 4);
    CHECK_EQ(v, CONTEND_ITERS * CONTEND_THREADS);
}
