/**
 * @file test_ps3.c
 * @brief The PS3 layer's pieces that need no lifted program: the SPU image
 * hash against relift-ps3's spu::content_hash, the sysPrxForUser FNIDs
 * against their names, the dev_hdd0 folder's open, write, seek, size,
 * read and close, the LV2 wait objects across host threads, and the
 * reservation granule shared by lwarx and stwcx. with the SPUs' getllar
 * and putllc, and the RSX puller's jumps, call and return, non-incrementing
 * methods, reference register and labels, and the RSX texture layouts
 * (swizzle order, linear pitch), the texel formats and the unit checks.
 */
#include "ps3.h"
#include "ppc.h"
#include "rsx.h"
#include "rsx_tex.h"
#include "runner.h"
#include "stop_report.h"

#include <pthread.h>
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
    CHECK(!rl_ps3_reserved(RL_PS3_IMPORT_BASE - 1, 1));
    CHECK(RL_PS3_USER_BASE + RL_PS3_USER_MEMORY <= RL_PS3_IMPORT_BASE);
    CHECK(rl_ps3_reserved(RL_PS3_RSX_BASE, 1));
    CHECK(rl_ps3_reserved(RL_PS3_RSX_BASE + RL_PS3_RSX_SIZE - 1, 1));
    CHECK(!rl_ps3_reserved(RL_PS3_RSX_BASE + RL_PS3_RSX_SIZE, 1));
    CHECK(rl_ps3_reserved(RL_PS3_IMPORT_BASE + RL_PS3_IMPORT_SIZE, 1));
    CHECK(RL_PS3_USER_BASE + RL_PS3_USER_MEMORY <= RL_PS3_RSX_BASE);
    rl_ps3_memory_reset();
}

/** @brief One LV2 system call through ppu_sync.c and mmapper.c with up to four arguments; gives r3. */
static uint64_t sync4(rl_ctx *c, uint64_t n, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    c->r[3] = a0;
    c->r[4] = a1;
    c->r[5] = a2;
    c->r[6] = a3;
    uint64_t r = 0;
    bool stop = false;
    if (!rl_ps3_sync_call(c, n, &r, &stop) && !rl_ps3_mmapper_call(c, n, &r))
        return 0xFFFFFFFFu;
    return stop ? 0xFFFFFFFEu : r;
}

#define WAIT_ITEMS 2000u

typedef struct waiter_arg {
    uint32_t items, slots, port;
    uint64_t sum;
} waiter_arg;

static void *waiter_body(void *p)
{
    waiter_arg *a = p;
    rl_ctx c;
    memset(&c, 0, sizeof c);
    for (uint32_t i = 1; i <= WAIT_ITEMS; i++) {
        if (sync4(&c, 92, a->items, 0, 0, 0) != RL_PS3_OK)
            return NULL;
        a->sum += i;
        if (sync4(&c, 94, a->slots, 1, 0, 0) != RL_PS3_OK)
            return NULL;
    }
    for (uint64_t i = 0; i < 8; i++)
        while (sync4(&c, 138, a->port, i, i * 3, 7) != RL_PS3_OK)
            rl_host_yield();
    return a;
}

TEST(ps3_lv2_wait_objects_hand_off_across_host_threads)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    CHECK(rl_ps3_mem_init());
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ps3_threads_reset(t, 0xD0000000u, 0x100000u);
    rl_ps3_memory_reset();
    CHECK(rl_ps3_map(0x20000, 0x1000));
    rl_ctx c;
    memset(&c, 0, sizeof c);
    uint32_t out = 0x20000;

    CHECK_EQ(sync4(&c, 100, out, out + 0x100, 0, 0), RL_PS3_OK);
    uint32_t m = rl_ps3_ld32(out);
    CHECK_EQ(sync4(&c, 102, m, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 102, m, 0, 0, 0), 0x80010008u);
    CHECK_EQ(sync4(&c, 104, m, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 104, m, 0, 0, 0), 0x80010009u);
    CHECK_EQ(sync4(&c, 105, out + 4, m, 0, 0), RL_PS3_OK);
    uint32_t cv = rl_ps3_ld32(out + 4);
    CHECK_EQ(sync4(&c, 107, cv, 1000, 0, 0), 0x80010009u);
    CHECK_EQ(sync4(&c, 102, m, 0, 0, 0), RL_PS3_OK);
    uint64_t t0 = rl_clock_ns();
    CHECK_EQ(sync4(&c, 107, cv, 2000, 0, 0), 0x8001000Bu);
    CHECK(rl_clock_ns() - t0 >= 2000000u);
    CHECK_EQ(sync4(&c, 101, m, 0, 0, 0), 0x8001000Au);
    CHECK_EQ(sync4(&c, 104, m, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 106, cv, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 101, m, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 102, m, 0, 0, 0), RL_PS3_ESRCH);

    waiter_arg a = {0};
    CHECK_EQ(sync4(&c, 90, out, 0, 0, 4), RL_PS3_OK);
    a.items = rl_ps3_ld32(out);
    CHECK_EQ(sync4(&c, 90, out, 0, 4, 4), RL_PS3_OK);
    a.slots = rl_ps3_ld32(out);
    CHECK_EQ(sync4(&c, 94, a.slots, 1, 0, 0), 0x8001000Au);
    CHECK_EQ(sync4(&c, 93, a.items, 0, 0, 0), 0x8001000Au);
    CHECK_EQ(sync4(&c, 128, out, 0, 0, 4), RL_PS3_OK);
    uint32_t q = rl_ps3_ld32(out);
    CHECK_EQ(sync4(&c, 134, out, 1, 0x77, 0), RL_PS3_OK);
    a.port = rl_ps3_ld32(out);
    CHECK_EQ(sync4(&c, 138, a.port, 1, 2, 3), 0x80010016u);
    CHECK_EQ(sync4(&c, 136, a.port, q, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 136, a.port, q, 0, 0), 0x80010015u);
    t0 = rl_clock_ns();
    CHECK_EQ(sync4(&c, 130, q, 0, 1000, 0), 0x8001000Bu);
    CHECK(rl_clock_ns() - t0 >= 1000000u);

    pthread_t h;
    CHECK_EQ(pthread_create(&h, NULL, waiter_body, &a), 0);
    for (uint32_t i = 1; i <= WAIT_ITEMS; i++) {
        CHECK_EQ(sync4(&c, 92, a.slots, 0, 0, 0), RL_PS3_OK);
        CHECK_EQ(sync4(&c, 94, a.items, 1, 0, 0), RL_PS3_OK);
    }
    uint64_t d1 = 0, d2 = 0;
    for (uint64_t i = 0; i < 8; i++) {
        CHECK_EQ(sync4(&c, 130, q, 0, 0, 0), RL_PS3_OK);
        CHECK_EQ(c.r[4], 0x77u);
        CHECK_EQ(c.r[5], i);
        CHECK_EQ(c.r[7], 7u);
        d1 += c.r[5];
        d2 += c.r[6];
    }
    void *ret = NULL;
    CHECK_EQ(pthread_join(h, &ret), 0);
    CHECK(ret == &a);
    CHECK_EQ(a.sum, (uint64_t)WAIT_ITEMS * (WAIT_ITEMS + 1) / 2);
    CHECK_EQ(d1, 28u);
    CHECK_EQ(d2, 84u);
    CHECK_EQ(sync4(&c, 114, a.slots, out, 0, 0), RL_PS3_OK);
    CHECK_EQ(rl_ps3_ld32(out), 4u);
    CHECK_EQ(sync4(&c, 131, q, 0, 0, 0), 0x8001000Au);
    CHECK_EQ(sync4(&c, 137, a.port, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 135, a.port, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 129, q, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 91, a.items, 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 91, a.slots, 0, 0, 0), RL_PS3_OK);

    uint32_t areas[8], nareas = 0;
    while (nareas < 8 && sync4(&c, 330, 0x10000000u, 0x40f, 0, out) == RL_PS3_OK) {
        uint32_t area = rl_ps3_ld32(out);
        CHECK(area >= RL_PS3_USER_BASE + RL_PS3_USER_MEMORY);
        CHECK(!rl_ps3_reserved(area, 0x10000000u));
        CHECK(!rl_ps3_loaded(area, 0x10000000u));
        CHECK((uint64_t)area + 0x10000000u <= 0xC0000000u);
        CHECK(area >= RL_PS3_RSX_BASE + RL_PS3_RSX_SIZE || (uint64_t)area + 0x10000000u <= RL_PS3_RSX_BASE);
        areas[nareas++] = area;
    }
    CHECK_EQ(nareas, 7u);
    CHECK_EQ(sync4(&c, 330, 0x10000000u, 0x40f, 0, out), RL_PS3_ENOMEM);
    for (uint32_t i = 0; i < nareas; i++)
        CHECK_EQ(sync4(&c, 331, areas[i], 0, 0, 0), RL_PS3_OK);
    CHECK_EQ(sync4(&c, 331, areas[0], 0, 0, 0), RL_PS3_EINVAL);
    rl_ps3_memory_reset();
    rl_thread_free(t);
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
static void fifo(uint32_t io, uint32_t w) { rl_ps3_st32(0x30000000u + io, w); }

TEST(ps3_the_rsx_2d_classes_write_inline_words_and_copy_memory)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    CHECK(rl_ps3_mem_init());
    CHECK(rl_ps3_map(0x30000000u, 0x100000u));
    rl_ps3_rsx_reset();
    CHECK(rl_ps3_rsx_init(0x30000000u, 0x100000u, RL_PS3_RSX_FIFO_START));
    const uint32_t words[] = {
        (1u << 18) | (3u << 13) | 0x188u, 0xFEED0000u,
        (1u << 18) | (3u << 13) | 0x30cu, 0x100u,
        (2u << 18) | (3u << 13) | 0x300u, 0x0bu, 0x10001000u,
        (3u << 18) | (5u << 13) | 0x304u, 1u, (1u << 16) | 3u, (1u << 16) | 3u,
        (4u << 18) | (5u << 13) | 0x400u, 0x11223344u, 0x55667788u, 0x99AABBCCu, 0u,
        (2u << 18) | (1u << 13) | 0x184u, 0xFEED0000u, 0xFEED0001u,
        (8u << 18) | (1u << 13) | 0x30cu, 0x104u, 0x2000u, 0x10u, 0x20u, 8u, 2u, 0x101u, 0u,
    };
    uint32_t at = 0x1000;
    rl_ps3_st32(RL_PS3_RSX_LOCAL_BASE + 0x114u, 0xA1A2A3A4u);
    rl_ps3_st32(RL_PS3_RSX_LOCAL_BASE + 0x118u, 0xB1B2B3B4u);
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++, at += 4)
        fifo(at, words[i]);
    rl_ps3_st32(RL_PS3_RSX_CTRL, at);
    for (int i = 0; i < 2000 && rl_ps3_ld32(RL_PS3_RSX_CTRL + 4) != at; i++)
        rl_sleep_ns(1000000);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_CTRL + 4), at);
    CHECK(!rl_ps3_rsx_stopped());
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + 0x100u), 0u);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + 0x104u), 0x11223344u);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + 0x10cu), 0x99AABBCCu);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + 0x110u), 0u);
    CHECK_EQ(rl_ps3_ld32(0x30002000u), 0x11223344u);
    CHECK_EQ(rl_ps3_ld32(0x30002004u), 0x55667788u);
    CHECK_EQ(rl_ps3_ld32(0x30002020u), 0xA1A2A3A4u);
    CHECK_EQ(rl_ps3_ld32(0x30002024u), 0xB1B2B3B4u);
    rl_ps3_rsx_reset();
}

TEST(ps3_the_rsx_puller_follows_jumps_calls_and_non_incrementing_methods)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    CHECK(rl_ps3_mem_init());
    CHECK(rl_ps3_map(0x30000000u, 0x100000u));
    rl_ps3_rsx_reset();
    CHECK(rl_ps3_rsx_init(0x30000000u, 0x100000u, RL_PS3_RSX_FIFO_START));
    uint32_t off = 0;
    CHECK(rl_ps3_rsx_offset(0x30001234u, &off));
    CHECK_EQ(off, 0x1234u);
    CHECK(rl_ps3_rsx_offset(RL_PS3_RSX_LOCAL_BASE + 0x40u, &off));
    CHECK_EQ(off, 0x40u);
    fifo(0x1000, 0x20001100u);
    fifo(0x1100, 0x00001202u);
    fifo(0x1104, (1u << 18) | 0x50u);
    fifo(0x1108, 5);
    fifo(0x110c, (1u << 18) | 0x64u);
    fifo(0x1110, 0x20);
    fifo(0x1114, (1u << 18) | 0x6cu);
    fifo(0x1118, 0xABCD);
    fifo(0x111c, 0x00001301u);
    fifo(0x1200, (2u << 18) | 0x1d6cu);
    fifo(0x1204, 0x30);
    fifo(0x1208, 0x11443322u);
    fifo(0x120c, 0x00020000u);
    fifo(0x1300, 0x40000000u | (2u << 18) | 0x50u);
    fifo(0x1304, 6);
    fifo(0x1308, 7);
    rl_ps3_st32(RL_PS3_RSX_CTRL, 0x130cu);
    for (int i = 0; i < 2000 && rl_ps3_ld32(RL_PS3_RSX_CTRL + 4) != 0x130cu; i++)
        rl_sleep_ns(1000000);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_CTRL + 4), 0x130cu);
    CHECK(!rl_ps3_rsx_stopped());
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_CTRL + 8), 7u);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LABELS + 0x20), 0xABCDu);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LABELS + 0x30), 0x11223344u);
    rl_ps3_rsx_reset();
}

TEST(ps3_rsx_swizzled_textures_interleave_x_then_y)
{
    CHECK_EQ(rl_ps3_tex_swizzle(0, 0, 4, 4), 0u);
    CHECK_EQ(rl_ps3_tex_swizzle(1, 0, 4, 4), 1u);
    CHECK_EQ(rl_ps3_tex_swizzle(0, 1, 4, 4), 2u);
    CHECK_EQ(rl_ps3_tex_swizzle(3, 3, 4, 4), 15u);
    CHECK_EQ(rl_ps3_tex_swizzle(2, 1, 4, 4), 6u);
    CHECK_EQ(rl_ps3_tex_swizzle(7, 0, 8, 2), 13u);
    CHECK_EQ(rl_ps3_tex_swizzle(4, 1, 8, 2), 10u);
    CHECK_EQ(rl_ps3_tex_swizzle(0, 3, 2, 4), 6u);
    CHECK_EQ(rl_ps3_tex_swizzle(1, 2, 2, 4), 5u);
    uint8_t src[4 * 16], out[4 * 16];
    for (uint32_t i = 0; i < 16; i++)
        put32(src + 4 * i, 0xFF000000u | i);
    rl_ps3_tex t = {.format = RL_PS3_TEX_A8R8G8B8, .width = 4, .height = 4};
    rl_ps3_tex_to_rgba(&t, src, out);
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 4; x++) {
            CHECK_EQ(out[(y * 4 + x) * 4 + 2], rl_ps3_tex_swizzle(x, y, 4, 4));
            CHECK_EQ(out[(y * 4 + x) * 4 + 3], 0xFFu);
        }
}

TEST(ps3_rsx_texels_convert_to_rgba8)
{
    const uint8_t r565[6] = {0xF8, 0x00, 0x07, 0xE0, 0x84, 0x10};
    uint8_t out[16];
    rl_ps3_tex t = {.format = RL_PS3_TEX_R5G6B5, .linear = 1, .width = 3, .height = 1, .pitch = 6};
    rl_ps3_tex_to_rgba(&t, r565, out);
    const uint8_t want565[12] = {255, 0, 0, 255, 0, 255, 0, 255, 132, 130, 132, 255};
    CHECK(!memcmp(out, want565, 12));
    const uint8_t a1[4] = {0x7C, 0x00, 0x80, 0x1F};
    t = (rl_ps3_tex){.format = RL_PS3_TEX_A1R5G5B5, .linear = 1, .width = 2, .height = 1, .pitch = 4};
    rl_ps3_tex_to_rgba(&t, a1, out);
    const uint8_t want1[8] = {255, 0, 0, 0, 0, 0, 255, 255};
    CHECK(!memcmp(out, want1, 8));
    const uint8_t a4[2] = {0x8F, 0x30};
    t = (rl_ps3_tex){.format = RL_PS3_TEX_A4R4G4B4, .linear = 1, .width = 1, .height = 1, .pitch = 2};
    rl_ps3_tex_to_rgba(&t, a4, out);
    const uint8_t want4[4] = {255, 51, 0, 136};
    CHECK(!memcmp(out, want4, 4));
    const uint8_t lin[16] = {0x80, 0x10, 0x20, 0x30, 0xEE, 0xEE, 0xEE, 0xEE, 0x40, 0x50, 0x60, 0x70, 0xEE, 0xEE, 0xEE, 0xEE};
    t = (rl_ps3_tex){.format = RL_PS3_TEX_A8R8G8B8, .linear = 1, .width = 1, .height = 2, .pitch = 8};
    CHECK_EQ(rl_ps3_tex_span(&t), 12u);
    rl_ps3_tex_to_rgba(&t, lin, out);
    const uint8_t want8[8] = {0x10, 0x20, 0x30, 0x80, 0x50, 0x60, 0x70, 0x40};
    CHECK(!memcmp(out, want8, 8));
    CHECK_EQ(rl_ps3_tex_remap(0xAAE4u, 0), 0u);
    CHECK_EQ(rl_ps3_tex_remap(0xAAE4u, 3), 3u);
    CHECK_EQ(rl_ps3_tex_remap(0xAA1Bu, 3), 2u);
    CHECK_EQ(rl_ps3_tex_remap(0xAA1Bu, 0), 1u);
    CHECK_EQ(rl_ps3_tex_remap(0xAAE4u & ~0x0300u, 3), 4u);
    CHECK_EQ(rl_ps3_tex_remap(0xA9E4u, 3), 5u);
}

TEST(ps3_rsx_texture_units_name_what_they_do_not_model)
{
    static uint32_t reg[0x2000];
    char why[256];
    rl_ps3_tex t;
    memset(reg, 0, sizeof reg);
    const uint32_t u = 2, b = (0x1A00u + 32u * u) / 4;
    reg[b] = 0x1000u;
    reg[b + 1] = 0x00018000u | (0xA5u << 8) | 0x20u | 8u | 1u;
    reg[(0x1840u + 4u * u) / 4] = 32;
    reg[b + 2] = 0x00030303u;
    reg[b + 3] = 0x80000000u;
    reg[b + 4] = 0xAAE4u;
    reg[b + 5] = 0x01010000u;
    reg[b + 6] = (8u << 16) | 4u;
    CHECK_EQ(rl_ps3_tex_read(reg, u, &t, why, sizeof why), 0);
    CHECK_EQ(t.width, 8u);
    CHECK_EQ(t.height, 4u);
    CHECK_EQ(t.offset, 0x1000u);
    CHECK_EQ(t.loc, 0u);
    CHECK_EQ(t.format, (uint32_t)RL_PS3_TEX_A8R8G8B8);
    CHECK_EQ(t.wrap_s, (uint32_t)RL_PS3_TEX_CLAMP_TO_EDGE);
    CHECK_EQ(t.linear, 1u);
    reg[b + 1] |= 4u;
    CHECK_EQ(rl_ps3_tex_read(reg, u, &t, why, sizeof why), -1);
    CHECK(strstr(why, "cube maps") != NULL);
    reg[b + 1] &= ~4u;
    reg[(0x1840u + 4u * u) / 4] = 16;
    CHECK_EQ(rl_ps3_tex_read(reg, u, &t, why, sizeof why), -1);
    CHECK(strstr(why, "pitch 16") != NULL);
    reg[(0x1840u + 4u * u) / 4] = 32;
    CHECK_EQ(rl_ps3_tex_read(reg, u, &t, why, sizeof why), 0);
    CHECK_EQ(t.pitch, 32u);
    reg[b + 1] = (reg[b + 1] & ~0xFF00u) | (0x9Eu << 8);
    CHECK_EQ(rl_ps3_tex_read(reg, u, &t, why, sizeof why), -1);
    CHECK(strstr(why, "format 0x9e") != NULL);
    reg[b + 1] = (reg[b + 1] & ~0xFF00u) | (0xA5u << 8);
    reg[b + 3] |= 2u << 4;
    CHECK_EQ(rl_ps3_tex_read(reg, u, &t, why, sizeof why), -1);
    CHECK(strstr(why, "anisotropic") != NULL);
    reg[b + 3] = 0;
    CHECK_EQ(rl_ps3_tex_read(reg, u, &t, why, sizeof why), -1);
    CHECK(strstr(why, "not enabled") != NULL);
}

/** @brief Starts the RSX over a 1 MiB IO map at 0x30000000 for the puller tests. */
static void rsx_up(void)
{
    static const rl_guest_desc guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = 79800000};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    CHECK(rl_ps3_mem_init());
    CHECK(rl_ps3_map(0x30000000u, 0x100000u));
    rl_ps3_rsx_reset();
    CHECK(rl_ps3_rsx_init(0x30000000u, 0x100000u, RL_PS3_RSX_FIFO_START));
}

/** @brief Writes n words at io and moves PUT past them; waits until the puller reaches PUT. */
static void rsx_run(uint32_t io, const uint32_t *w, size_t n)
{
    for (size_t i = 0; i < n; i++)
        fifo(io + 4u * (uint32_t)i, w[i]);
    uint32_t put = io + 4u * (uint32_t)n;
    rl_ps3_st32(RL_PS3_RSX_CTRL, put);
    for (int i = 0; i < 2000 && rl_ps3_ld32(RL_PS3_RSX_CTRL + 4) != put; i++)
        rl_sleep_ns(1000000);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_CTRL + 4), put);
    CHECK(!rl_ps3_rsx_stopped());
}

/** @brief A program's first frame: a clear and a depth-tested draw before any surface is set, then a Z16 surface and
 * a Z24S8 one, each cleared. */
TEST(ps3_rsx_draws_before_a_surface_touch_nothing_and_depth_formats_switch)
{
    rsx_up();
    const uint32_t zoff = 0x10000u;
    rl_ps3_st32(RL_PS3_RSX_LOCAL_BASE + zoff, 0x11111111u);
    const uint32_t before[] = {
        (1u << 18) | 0x0a74u, 1u,
        (1u << 18) | 0x1d8cu, 0xFFFFFFFFu,
        (1u << 18) | 0x1d94u, 0xF3u,
        (1u << 18) | 0x1808u, 5u,
        (1u << 18) | 0x1814u, 2u,
        (1u << 18) | 0x1808u, 0u,
    };
    rsx_run(0x1000, before, sizeof before / sizeof before[0]);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + zoff), 0x11111111u);
    const uint32_t z16[] = {
        (1u << 18) | 0x0198u, 0xFEED0000u,
        (2u << 18) | 0x0200u, 4u << 16, 2u << 16,
        (1u << 18) | 0x0208u, (1u << 8) | (1u << 5) | 5u,
        (1u << 18) | 0x0214u, zoff,
        (1u << 18) | 0x022cu, 8u,
        (1u << 18) | 0x0220u, 0u,
        (1u << 18) | 0x1d8cu, 0xABCDu,
        (1u << 18) | 0x1d94u, 1u,
    };
    rsx_run(0x1100, z16, sizeof z16 / sizeof z16[0]);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + zoff), 0xABCDABCDu);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + zoff + 8u), 0xABCDABCDu);
    const uint32_t z24[] = {
        (1u << 18) | 0x0208u, (1u << 8) | (2u << 5) | 5u,
        (1u << 18) | 0x022cu, 16u,
        (1u << 18) | 0x1d8cu, 0x12345678u,
        (1u << 18) | 0x1d94u, 3u,
    };
    rsx_run(0x1200, z24, sizeof z24 / sizeof z24[0]);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + zoff), 0x12345678u);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + zoff + 12u), 0x12345678u);
    CHECK_EQ(rl_ps3_ld32(RL_PS3_RSX_LOCAL_BASE + zoff + 16u), 0x12345678u);
    rl_ps3_rsx_reset();
}

TEST(ps3_rsx_depth_formats_map_to_their_own_vulkan_formats)
{
    CHECK_EQ(rl_ps3_rsx_vk_depth_format(RL_PS3_RSX_RT_FORMAT_RESET), 124u);
    CHECK_EQ(rl_ps3_rsx_vk_depth_format((1u << 8) | (1u << 5) | 5u), 124u);
    CHECK_EQ(rl_ps3_rsx_vk_depth_format((1u << 8) | (2u << 5) | 5u), 125u);
    CHECK_EQ(rl_ps3_rsx_vk_depth_format((1u << 8) | 5u), 0u);
    CHECK_EQ(rl_ps3_rsx_vk_depth_format((1u << 8) | (3u << 5) | 5u), 0u);
}

/** @brief The child of the stop test: a named RSX stop while this thread spins on a label without a call, as a
 * lifted PPU loop polling a label does. */
static void rsx_stop_while_spinning(void)
{
    rsx_up();
    fifo(0x1000, (1u << 18) | 0x0080u);
    fifo(0x1004, 0x5555u);
    rl_ps3_st32(RL_PS3_RSX_CTRL, 0x1008u);
    for (;;)
        (void)__atomic_load_n((volatile uint32_t *)(void *)(rl_ps3_mem() + RL_PS3_RSX_LABELS + 0x40u), __ATOMIC_ACQUIRE);
}

TEST(ps3_a_named_rsx_stop_ends_the_process_while_a_ppu_thread_spins)
{
    uint64_t t0 = rl_clock_ns();
    check_stop_report(rsx_stop_while_spinning, "ps3", "RSX: channel method 0x0080 (data 0x00005555) is not modelled");
    CHECK(rl_clock_ns() - t0 < 10ull * 1000000000ull);
}

/** @brief A 3-word inline transfer padded to 4 words, as librsx sends a float3 constant: the pad word lies outside the
 * 3x1 image and writes nothing (it must not land a row further on). */
TEST(ps3_the_rsx_image_from_cpu_drops_words_past_its_image)
{
    rsx_up();
    rl_ps3_st32(0x30003000u, 0xC0FFEEu);
    rl_ps3_st32(0x3000200cu, 0xBEEFu);
    const uint32_t w[] = {
        (1u << 18) | (3u << 13) | 0x184u, 0xFEED0001u,
        (1u << 18) | (3u << 13) | 0x188u, 0xFEED0001u,
        (1u << 18) | (3u << 13) | 0x30cu, 0x2000u,
        (2u << 18) | (3u << 13) | 0x300u, 0x0bu, 0x10001000u,
        (3u << 18) | (5u << 13) | 0x304u, 0u, (1u << 16) | 3u, (1u << 16) | 3u,
        (4u << 18) | (5u << 13) | 0x400u, 0x11111111u, 0x22222222u, 0x33333333u, 0u,
    };
    rsx_run(0x1000, w, sizeof w / sizeof w[0]);
    CHECK_EQ(rl_ps3_ld32(0x30002000u), 0x11111111u);
    CHECK_EQ(rl_ps3_ld32(0x30002008u), 0x33333333u);
    CHECK_EQ(rl_ps3_ld32(0x3000200cu), 0xBEEFu);
    CHECK_EQ(rl_ps3_ld32(0x30003000u), 0xC0FFEEu);
    rl_ps3_rsx_reset();
}
