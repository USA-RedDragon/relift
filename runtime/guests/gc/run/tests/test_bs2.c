/**
 * @file test_bs2.c
 * @brief BS2 must load the apploader and honor its requests before entering a DOL.
 */
#include "gcmain.h"
#include "ppc.h"
#include "runner.h"
#include <unistd.h>
#include <stdio.h>
#include <string.h>

static void word(uint8_t *p, uint32_t v)
{
    for (int i = 3; i >= 0; --i, v >>= 8)
        p[i] = (uint8_t)v;
}

static void expect(uint64_t a, uint64_t b) { CHECK_EQ(a, b); }

static uint64_t installed_sc(rl_ctx *c, uint8_t *ram)
{
    expect(c->pc, 0xc00);
    expect(c->msr, 0x1000);
    expect(c->spr[0], 0x81200008);
    expect(c->spr[1], 0xb032);
    ram[0x4020]++;
    c->msr = c->spr[1];
    return c->spr[0];
}

static uint64_t program_handler(rl_ctx *c, uint8_t *ram)
{
    expect(c->pc, 0x700);
    expect(c->msr, 0x1000);
    expect(c->spr[0], 0x81200010);
    expect(c->spr[1], 0x2b032);
    ram[0x4021]++;
    c->msr = c->spr[1] & 0x87c0ffff;
    return c->spr[0] + 4;
}

static uint64_t callbacks(rl_ctx *c, uint8_t *ram)
{
    bool wii = ram[0x18] == 0x5d;
    expect(c->r[3], wii ? 0x80004000 : 0x80003100);
    expect(ram[0x1200000], 0x47);
    expect(ram[0x8000], 0);
    uint8_t *table = ram + (wii ? 0x4000 : 0x3100);
    word(table, 0x81200004);
    word(table + 4, 0x81200008);
    word(table + 8, 0x8120000c);
    return c->lr;
}

static uint64_t init(rl_ctx *c, uint8_t *ram)
{
    expect(c->r[3], 0x81300000);
    c->pc = 0x81200008;
    expect(rl_ppc_trap(c, ram, RL_PPC_TRAP_SC), RL_OK);
    expect(c->pc, 0x81200008);
    word(ram + 0xc00, 0x60000000);
    c->msr = 0xb032;
    expect(rl_ppc_trap(c, ram, RL_PPC_TRAP_SC), RL_OK);
    expect(c->msr, 0xb032);
    expect(ram[0x4020], 1);
    expect(rl_ppc_guard_trap(c, ram, RL_PPC_TRAP_PROGRAM, 0x81200010, 0x7fe00008), RL_PENDING);
    expect(ram[0x4021], 1);
    expect(c->pend.kind, RL_PEND_REDIRECT);
    expect(c->pend.pc, 0x81200014);
    c->pend.kind = RL_PEND_NONE;
    ram[0x4000] = 1;
    return c->lr;
}

static uint64_t request(rl_ctx *c, uint8_t *ram)
{
    expect(c->r[3], 0x81300004);
    expect(c->r[4], 0x81300008);
    expect(c->r[5], 0x8130000c);
    word(ram + 0x1300004, 0x80008000);
    word(ram + 0x1300008, 4);
    word(ram + 0x130000c, ram[0x18] == 0x5d ? 0x2480 / 4 : 0x2480);
    c->r[3] = ram[0x4000]++ == 1;
    return c->lr;
}

static uint64_t finish(rl_ctx *c, uint8_t *ram)
{
    expect(ram[0x4000], 3);
    expect(memcmp(ram + 0x8000, "test", 4), 0);
    c->r[3] = 0x80008000;
    return c->lr;
}

TEST(gc_disc_read_overwrites_armed_texture_pages)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_size(&vm, 1ull << 32, 0), 0);
    CHECK_EQ(rl_vm_set(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE, RL_VM_RW, 0, RL_VM_FRESH), 0);
    rl_fault_install(&vm);
    rl_wstamp *w = rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
    CHECK(w != NULL);
    uint8_t *ram = vm.base + RL_GC_MEM1_CACHED;
    rl_gc *m = rl_gc_create_on(ram);
    CHECK(m != NULL);
    static const uint8_t image[256 * 1024] = {[128 * 1024] = 0x5a};
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "gc-dma-test-XXXXXX"));
    snprintf(path, sizeof path, "%s/image.gcm", dir);
    FILE *f = fopen(path, "wbx");
    CHECK(f != NULL);
    CHECK_EQ(fwrite(image, 1, sizeof image, f), sizeof image);
    CHECK_EQ(fclose(f), 0);
    CHECK(rl_gc_mount_disc(m, path));
    uint64_t addr = RL_GC_MEM1_CACHED + 128 * 1024;
    uint64_t stamp = rl_wstamp_arm(w, addr, 1);
    bool ok = rl_gc_disc_read(m, 0, ram, sizeof image);
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
    CHECK(ok);
    CHECK_EQ(memcmp(ram, image, sizeof image), 0);
    CHECK(rl_wstamp_arm(w, addr, 1) > stamp);
    rl_wstamp_free(w);
    rl_vm_destroy(&vm);
}

static void bs2(rl_gc_model model)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static const rl_fn_entry fns[] = {{0x700, 4, 0, program_handler}, {0xc00, 4, 0, installed_sc},
                                      {0x81200000, 4, 0, callbacks}, {0x81200004, 4, 0, init},
                                      {0x81200008, 4, 0, request}, {0x8120000c, 4, 0, finish}};
    static const rl_unit u = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 6,
                              .fns = fns, .name = "loader"};
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create_model(model);
    rl_gc_run_attach(m);
    uint8_t image[0x2484] = "GN4E01";
    if (model == RL_GC_WII)
        word(image + 24, 0x5d1c9ea3);
    else
        word(image + 28, 0xc2339f3d);
    word(image + 0x2450, 0x81200000);
    word(image + 0x2454, 32);
    image[0x2460] = 0x47;
    memcpy(image + 0x2480, "test", 4);
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "gc-bs2-test-XXXXXX"));
    snprintf(path, sizeof path, "%s/image.gcm", dir);
    FILE *f = fopen(path, "wbx");
    CHECK(f != NULL);
    CHECK_EQ(fwrite(image, 1, sizeof image, f), sizeof image);
    CHECK_EQ(fclose(f), 0);
    CHECK(rl_gc_mount_disc(m, path));
    uint8_t *ram = rl_gc_mem1(m);
    ram[0x8000] = 42;
    uint32_t entry = 0;
    CHECK(rl_gc_bs2(m, t->ctx, ram, &entry));
    CHECK_EQ(entry, 0x80008000);
    CHECK_EQ(memcmp(ram, image, 32), 0);
    CHECK_EQ(ram[0x20], 0x0d);
    CHECK_EQ(ram[0x28], 1);
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
}

TEST(gc_bs2_runs_callbacks_and_copies_disc_data) { bs2(RL_GC_GAMECUBE); }
TEST(wii_bs2_handles_word_offsets_and_preserves_low_memory) { bs2(RL_GC_WII); }
