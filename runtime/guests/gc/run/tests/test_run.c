/**
 * @file test_run.c
 * @brief The GameCube run layer with hand-written lifted code shaped like
 * the emitter's: the CPU's accesses outside MEM1's cached window in memory
 * order (MEM1's uncached window, the EXI registers), a UART write through
 * them, and the halt of a branch to itself ending rl_call_guest.
 */
#include "gcmain.h"
#include "gxvk.h"
#include "ppc.h"
#include "runner.h"
#include "stop_report.h"
#include <unistd.h>
#include "vkdev.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* These are the same plain pointer accesses as the lifted cached path.
 * A deferred GPU store must precede even a partial, cross-page CPU store. */
static void put_copy(void *user)
{
    uint8_t *dst = user;
    for (unsigned i = 0; i < 32; ++i)
        dst[i] = (uint8_t)(0xa0 + i);
}

#if defined(__linux__)
static rl_gxvk *copy_renderer(void)
{
    rl_gxvk_require();
    rl_gxvk *g = rl_gxvk_create();
    const char *required = getenv("RELIFT_VK_DEVICE");
    if (!g && required && *required)
        t_fail(__FILE__, __LINE__, "required Vulkan renderer available", 0, 0, 0);
    return g;
}

TEST(gc_cpu_reads_pre_clear_efb_words_only_on_first_access)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_gxvk *g = copy_renderer();
    if (!g)
        return;
    rl_vm vm;
    CHECK_EQ(rl_vm_init_size(&vm, 1ull << 32, 0), 0);
    CHECK_EQ(rl_vm_set(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE, RL_VM_RW, 0, RL_VM_FRESH), 0);
    rl_fault_install(&vm);
    rl_wstamp *w = rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
    CHECK(w != NULL);
    uint8_t *ram = vm.base + RL_GC_MEM1_CACHED;
    rl_gxvk_set_mem1(g, ram, RL_GC_MEM1_SIZE, w);
    rlfl_copy c = {.src = {0, 0, 4, 4}, .to_texture = 1, .clear_color = 1, .clear_rgba = 0xff0000ff,
                   .filter = {0, 64, 0}, .format = 4, .clamp = 3};
    rl_gxvk_copy(g, &c);
    rl_gxvk_stats before, after;
    rl_gxvk_get_stats(g, &before);
    c.dest = 32;
    c.stride = 32;
    c.clear_rgba = 0x00ff00ff;
    rl_gxvk_copy(g, &c);
    c.dest += (uint32_t)vm.host_page;
    c.clear_rgba = 0x0000ffff;
    rl_gxvk_copy(g, &c);
    rl_gxvk_get_stats(g, &after);
    CHECK_EQ(after.submits, before.submits);
    CHECK_EQ(*(volatile uint8_t *)(ram + 32), 0xf8);
    CHECK_EQ(ram[33], 0);
    rl_gxvk_get_stats(g, &after);
    CHECK_EQ(after.submits, before.submits + 1);
    ram[c.dest + 1] = 0x55;
    CHECK_EQ(ram[c.dest], 7);
    CHECK_EQ(ram[c.dest + 1], 0x55);
    CHECK_EQ(ram[c.dest + 3], 0xe0);
    /* Both slots can now be reused. A shorter overlapping copy must keep
     * the old tail, and detaching must finish even unobserved writes. */
    c.src[3] = 8;
    c.stride = 0;
    c.clear_rgba = 0x0000ffff;
    rl_gxvk_copy(g, &c);
    c.stride = 32;
    c.clear_rgba = 0xffffffff;
    rl_gxvk_copy(g, &c);
    c.src[3] = 4;
    rl_gxvk_copy(g, &c);
    rl_gxvk_set_mem1(g, NULL, 0, NULL);
    CHECK_EQ(ram[c.dest], 0xff);
    CHECK_EQ(ram[c.dest + 1], 0xff);
    CHECK_EQ(ram[c.dest + 32], 0);
    CHECK_EQ(ram[c.dest + 33], 0x1f);
    rl_gxvk_destroy(g);
    rl_wstamp_free(w);
    rl_vm_destroy(&vm);
}

static rlvk_dev copy_device;
static unsigned copy_allocations, copy_buffers_freed, copy_frees_at_allocation;

static rlvk_result RLVK_CALL fail_copy_allocation(rlvk_handle device, const rlvk_memory_allocate_info *info,
                                                const void *allocator, rlvk_handle *memory)
{
    (void)device;
    (void)info;
    (void)allocator;
    (void)memory;
    ++copy_allocations;
    copy_frees_at_allocation = copy_buffers_freed;
    return -1; /* VK_ERROR_OUT_OF_HOST_MEMORY. */
}

static void RLVK_CALL count_copy_buffer_free(rlvk_handle device, rlvk_handle buffer, const void *allocator)
{
    ++copy_buffers_freed;
    copy_device.vkDestroyBuffer(device, buffer, allocator);
}

TEST(gc_deferred_efb_allocation_failure_frees_the_partial_buffer)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_gxvk *g = copy_renderer();
    if (!g)
        return;
    rl_vm vm;
    CHECK_EQ(rl_vm_init_size(&vm, 1ull << 32, 0), 0);
    CHECK_EQ(rl_vm_set(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE, RL_VM_RW, 0, RL_VM_FRESH), 0);
    rl_fault_install(&vm);
    rl_wstamp *w = rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
    CHECK(w != NULL);
    uint8_t *ram = vm.base + RL_GC_MEM1_CACHED;
    rl_gxvk_set_mem1(g, ram, RL_GC_MEM1_SIZE, w);
    rlfl_copy c = {.src = {0, 0, 4, 4}, .to_texture = 1, .clear_color = 1,
                   .clear_rgba = 0xff0000ff, .filter = {0, 64, 0}, .format = 4, .clamp = 3};
    rl_gxvk_copy(g, &c);
    /* The core device is mutable; replace only this isolated test process's
     * dispatch entries after all permanent renderer allocations are made. */
    rlvk_dev *device = (rlvk_dev *)rl_vkdev();
    copy_device = *device;
    copy_allocations = copy_buffers_freed = 0;
    device->vkAllocateMemory = fail_copy_allocation;
    device->vkDestroyBuffer = count_copy_buffer_free;
    c.stride = 32;
    c.clear_rgba = 0x00ff00ff;
    rl_gxvk_copy(g, &c);
    *device = copy_device;
    CHECK_EQ(copy_allocations, 1);
    CHECK_EQ(copy_buffers_freed, 1);
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(ram[i], i % 2 ? 0 : 0xf8);
    /* Retrying after allocation recovers must publish the following copy. */
    rl_gxvk_copy(g, &c);
    for (unsigned i = 0; i < 32; ++i)
        CHECK_EQ(*(volatile uint8_t *)(ram + i), i % 2 ? 0xe0 : 7);
    copy_allocations = copy_buffers_freed = 0;
    device->vkAllocateMemory = fail_copy_allocation;
    device->vkDestroyBuffer = count_copy_buffer_free;
    c.src[3] = 8;
    c.clear_rgba = 0x0000ffff;
    rl_gxvk_copy(g, &c);
    *device = copy_device;
    CHECK_EQ(copy_allocations, 1);
    /* Growth releases the old slot before allocating its replacement. */
    CHECK_EQ(copy_frees_at_allocation, 1);
    CHECK_EQ(copy_buffers_freed, 2);
    for (unsigned i = 0; i < 64; ++i)
        CHECK_EQ(ram[i], i < 32 ? (i % 2 ? 0xe0 : 7) : 0);
    rl_gxvk_copy(g, &c);
    rl_gxvk_set_mem1(g, NULL, 0, NULL);
    for (unsigned i = 0; i < 64; ++i)
        CHECK_EQ(ram[i], i % 2 ? 0x1f : 0);
    rl_gxvk_destroy(g);
    rl_wstamp_free(w);
    rl_vm_destroy(&vm);
}

TEST(gc_deferred_efb_snapshot_pressure_uses_synchronous_fallback)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_gxvk *g = copy_renderer();
    if (!g)
        return;
    rl_vm vm;
    CHECK_EQ(rl_vm_init_size(&vm, 1ull << 32, 0), 0);
    CHECK_EQ(rl_vm_set(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE, RL_VM_RW, 0, RL_VM_FRESH), 0);
    rl_fault_install(&vm);
    rl_wstamp *w = rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
    CHECK(w != NULL);
    uint8_t *ram = vm.base + RL_GC_MEM1_CACHED;
    rl_gxvk_set_mem1(g, ram, RL_GC_MEM1_SIZE, w);
    rlfl_copy c = {.src = {0, 0, 4, 4}, .to_texture = 1, .clear_color = 1,
                   .clear_rgba = 0xff0000ff, .filter = {0, 64, 0}, .format = 4, .clamp = 3};
    rl_gxvk_copy(g, &c);
    rl_gxvk_stats before, after;
    rl_gxvk_get_stats(g, &before);
    /* A 16 MiB staging budget fits twelve full 640x528 word planes. */
    const unsigned slots = (16u << 20) / (RL_GXVK_EFB_W * RL_GXVK_EFB_H * 4u);
    c.stride = 32;
    for (unsigned i = 0; i < slots; ++i) {
        c.dest = (uint32_t)(i * vm.host_page);
        rl_gxvk_copy(g, &c);
    }
    rl_gxvk_get_stats(g, &after);
    CHECK_EQ(after.submits, before.submits);
    c.dest = (uint32_t)(slots * vm.host_page);
    rl_gxvk_copy(g, &c);
    rl_gxvk_get_stats(g, &after);
    CHECK_EQ(after.submits, before.submits + 1);
    for (unsigned i = 0; i <= slots; ++i)
        for (unsigned byte = 0; byte < 32; ++byte)
            CHECK_EQ(*(volatile uint8_t *)(ram + i * vm.host_page + byte), byte % 2 ? 0 : 0xf8);
    /* Landing the old copies releases their slots for the next batch. */
    before = after;
    rl_gxvk_copy(g, &c);
    rl_gxvk_get_stats(g, &after);
    CHECK_EQ(after.submits, before.submits);
    rl_gxvk_set_mem1(g, NULL, 0, NULL);
    CHECK_EQ(ram[c.dest], 0xf8);
    rl_gxvk_destroy(g);
    rl_wstamp_free(w);
    rl_vm_destroy(&vm);
}

TEST(gc_deferred_efb_copies_match_eager_bytes_through_overwrites)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_gxvk *lazy = copy_renderer(), *eager = copy_renderer();
    if (!lazy || !eager) {
        rl_gxvk_destroy(lazy);
        rl_gxvk_destroy(eager);
        return;
    }
    rl_vm vm;
    CHECK_EQ(rl_vm_init_size(&vm, 1ull << 32, 0), 0);
    CHECK_EQ(rl_vm_set(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE, RL_VM_RW, 0, RL_VM_FRESH), 0);
    rl_fault_install(&vm);
    rl_wstamp *w = rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
    CHECK(w != NULL);
    uint8_t *ram = vm.base + RL_GC_MEM1_CACHED;
    uint8_t reference[8192];
    memset(reference, 0x5a, sizeof reference);
    memset(ram, 0x5a, sizeof reference);
    rl_gxvk_set_mem1(lazy, ram, RL_GC_MEM1_SIZE, w);
    rl_gxvk_set_mem1(eager, reference, sizeof reference, NULL);
    uint32_t seed = 0x17e5a123;
    for (unsigned i = 0; i < 96; ++i) {
        seed = seed * 1664525u + 1013904223u;
        unsigned format = (unsigned[]){4, 6, 11}[i % 3];
        bool half = (seed & 8) != 0;
        unsigned row = (half ? 1 : 2) * (format == 6 ? 64 : 32);
        rlfl_copy c = {.src = {0, 0, 8, 8}, .to_texture = 1,
                       .dest = ((seed >> 8) % 80) * 64, .stride = row,
                       .format = format, .half_scale = half, .clamp = 3,
                       .filter = {0, 64, 0}, .clear_color = 1, .clear_alpha = 1,
                       .clear_z = 1, .clear_rgba = seed, .clear_zvalue = seed & 0xffffff};
        /* Include stride gaps (synchronous fallback), overlapping copies,
         * and several outstanding pre-clear snapshots before observation. */
        if (i % 7 == 0)
            c.stride += 32;
        rl_gxvk_copy(eager, &c);
        rl_gxvk_copy(lazy, &c);
        if (i % 5 == 0) {
            unsigned at = c.dest + 1;
            reference[at] = (uint8_t)i;
            *(volatile uint8_t *)(ram + at) = (uint8_t)i;
        }
        if (i % 11 == 10) {
            for (unsigned at = 0; at < sizeof reference; ++at)
                CHECK_EQ(*(volatile uint8_t *)(ram + at), reference[at]);
        }
    }
    rl_gxvk_stats lazy_stats, eager_stats;
    rl_gxvk_get_stats(lazy, &lazy_stats);
    rl_gxvk_get_stats(eager, &eager_stats);
    CHECK(lazy_stats.submits < eager_stats.submits);
    /* Teardown is also an observation: no unconsumed copy may be lost. */
    rl_gxvk_set_mem1(lazy, NULL, 0, NULL);
    CHECK(memcmp(ram, reference, sizeof reference) == 0);
    rl_gxvk_destroy(lazy);
    rl_gxvk_destroy(eager);
    rl_wstamp_free(w);
    rl_vm_destroy(&vm);
}
#endif

TEST(gc_lifted_access_and_bus_aliases_observe_unwritten_copy_bytes)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_size(&vm, 1ull << 32, 0), 0);
    CHECK_EQ(rl_vm_set(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE, RL_VM_RW, 0, RL_VM_FRESH), 0);
    rl_fault_install(&vm);
    rl_wstamp *w = rl_wstamp_new(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE);
    CHECK(w != NULL);
    rl_gc *m = rl_gc_create_on(vm.base + RL_GC_MEM1_CACHED);
    CHECK(m != NULL);
    rl_gc_run_attach(m);
    rl_ctx c = {0};
    uint32_t off = (uint32_t)vm.host_page - 16;
    uint32_t addr = RL_GC_MEM1_CACHED + off;
    uint8_t *dst = vm.base + addr;
    for (unsigned path = 0; path < 4; ++path) {
        memset(dst, 0, 32);
        uint64_t before = rl_wstamp_arm(w, addr, 32);
        CHECK(rl_wstamp_defer(w, addr, 32, put_copy, dst));
        CHECK(rl_wstamp_arm(w, addr, 32) > before);
        if (path == 0)
            CHECK_EQ(*(volatile uint8_t *)(vm.base + addr + 17), 0xb1);
        else if (path == 1)
            CHECK_EQ(rl_gc_cpu_read(&c, vm.base, 0xc0000000u + off, 2), 0xa1a0);
        else if (path == 2)
            CHECK_EQ(rl_gc_cpu_read(&c, vm.base, off, 2), 0xa1a0);
        else
            memset(dst + 15, 0x55, 2);
        for (unsigned i = 0; i < 32; ++i)
            CHECK_EQ(dst[i], path == 3 && (i == 15 || i == 16) ? 0x55 : 0xa0 + i);
    }
    memset(dst, 0, 32);
    CHECK(rl_wstamp_defer(w, addr, 32, put_copy, dst));
    CHECK_EQ(rl_gc_psq_read(vm.base, addr + 13), UINT64_C(0xbdb5d5f600000000));
    memset(dst, 0, 32);
    CHECK(rl_wstamp_defer(w, addr, 32, put_copy, dst));
    rl_gc_psq_write(vm.base, addr + 13, UINT64_C(0x3ff0000000000000));
    CHECK_EQ(dst[12], 0xac);
    CHECK_EQ(rl_gc_psq_read(vm.base, addr + 13), UINT64_C(0x3ff0000000000000));
    CHECK_EQ(dst[17], 0xb1);
    /* A card DMA large enough for stdio to pass the caller's memory to
     * the kernel directly must not return EFAULT on protected MEM1. */
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "gc-efb-dma-XXXXXX"));
    snprintf(path, sizeof path, "%s/image.raw", dir);
    CHECK(rl_gc_mount_card(m, path));
    const uint32_t exi = 0xcc006800u, len = 128 * 1024;
    uint8_t *data = vm.base + RL_GC_MEM1_CACHED + len;
    for (unsigned write = 1; ; --write) {
        memset(data, write ? 0 : 0xff, len);
        CHECK(rl_wstamp_defer(w, RL_GC_MEM1_CACHED + len, 32, put_copy, data));
        rl_gc_write(m, exi, 4, 0x80);
        rl_gc_write(m, exi + 16, 4, write ? 0xf2005000 : 0x52005000);
        rl_gc_write(m, exi + 12, 4, 0x35);
        rl_gc_write(m, exi + 16, 4, 0);
        rl_gc_write(m, exi + 12, 4, 5);
        rl_gc_write(m, exi + 4, 4, len);
        rl_gc_write(m, exi + 8, 4, len);
        rl_gc_write(m, exi + 12, 4, write ? 7 : 3);
        rl_gc_write(m, exi, 4, 0);
        if (!write)
            break;
    }
    CHECK_EQ(data[31], 0xbf);
    CHECK_EQ(data[len - 1], 0);
    rl_gc_destroy(m);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
    rl_wstamp_free(w);
    rl_vm_destroy(&vm);
}

static uint8_t g_space[0x100];

/* Run lwz, cmplwi, beq until the interrupt deadline. CR initially holds a
 * different comparison, so even one skipped compare is observable. */
static void poll_to_irq(rl_ctx *c, int64_t budget, bool skip)
{
    c->pc = 0x80003100;
    c->r[3] = 1;
    c->cr[2] = 0;
    while (budget > 0) {
        if (c->pc == 0x80003100) {
            c->r[3] = 0;
            if (skip)
                budget = rl_gc_poll_budget(budget, 0x80001234, c->r[3]);
            c->pc += 4;
        } else if (c->pc == 0x80003104) {
            c->cr[2] = c->r[3] == 0;
            c->pc += 4;
        } else {
            c->pc = c->cr[2] ? 0x80003100 : 0x8000310c;
        }
        budget--;
    }
    c->time.budget = budget;
}

TEST(gc_zero_poll_preserves_the_exact_interrupt_boundary)
{
    rl_ctx slow = {0}, fast = {0};
    for (int64_t cycles = 1; cycles <= 100; cycles++) {
        poll_to_irq(&slow, cycles, false);
        poll_to_irq(&fast, cycles, true);
        CHECK_EQ(fast.pc, slow.pc);
        CHECK_EQ(fast.r[3], slow.r[3]);
        CHECK_EQ(fast.cr[2], slow.cr[2]);
        CHECK_EQ(fast.time.budget, slow.time.budget);
    }
    CHECK_EQ(rl_gc_poll_budget(4860, 0x817ffffc, 0), 3);
    CHECK_EQ(rl_gc_poll_budget(4860, 0x817ffffd, 0), 4860);
    CHECK_EQ(rl_gc_poll_budget(4860, 0x80000000, 1), 4860);
    CHECK_EQ(rl_gc_poll_budget(4860, 0xcc002000, 0), 4860);
    CHECK_EQ(rl_gc_poll_budget(4860, 0xc0000000, 0), 4860);
}

/* Memory order, first byte low, of a big-endian register value of n bytes. */
static uint64_t be(uint64_t v, unsigned n)
{
    uint64_t r = 0;
    for (unsigned i = 0; i < n; i++)
        r |= (v >> (8 * (n - 1 - i)) & 0xFFu) << (8 * i);
    return r;
}

static void exi_write(rl_ctx *c, uint8_t *mem, uint32_t reg, uint32_t v) { rl_gc_cpu_write(c, mem, 0xCC006800u + reg, 4, be(v, 4)); }

/* 0x80003100: selects the IPL chip, writes "ok\r" to its UART through
 * immediate transfers polled like libogc's, then `b .`. */
static uint64_t prog(rl_ctx *c, uint8_t *mem)
{
    static const uint32_t words[][2] = {{0xA0010000u, 4}, {0x6F6B0D00u, 3}};
    exi_write(c, mem, 0x0, 1u << 8 | 3u << 4);
    for (unsigned i = 0; i < 2; i++) {
        exi_write(c, mem, 0x10, words[i][0]);
        exi_write(c, mem, 0xC, (words[i][1] - 1) << 4 | 1u << 2 | 1u);
        while (rl_gc_cpu_read(c, mem, 0xCC00680Cu, 4) & be(1, 4))
            ;
    }
    exi_write(c, mem, 0x0, 0);
    if (rl_gc_halt(c, mem) != RL_OK)
        return RL_PENDING;
    return 0x80003100u;
}

/* 0x80003200: returns to LR. */
static uint64_t leaf(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[3] += 1;
    return c->lr;
}

static const rl_fn_entry fns[] = {{0x80003100u, 4, 0, prog}, {0x80003200u, 8, 0, leaf}};

TEST(gc_paired_mul_add_checks_both_lanes_before_committing)
{
    uint64_t one = UINT64_C(0x3ff0000000000000), half_ulp = UINT64_C(0x3e70000000000000);
    uint64_t x = 7, y = 9;
    uint32_t flags = 0;
    CHECK(!rl_gc_ps(1, one, one, one, UINT64_C(0x7ff0000000000001), 0, 0, &x, &y, &flags));
    CHECK(x == 7 && y == 9 && flags == 0);
    CHECK(rl_gc_ps(1, one, one, one, one, half_ulp, one, &x, &y, &flags));
    CHECK_EQ(x, one);
    CHECK_EQ(y, UINT64_C(0x4000000000000000));
    CHECK_EQ(flags, 0x82024000u);
    /* 1 + 2^-100 is not exactly one. Falling back preserves FI and XX. */
    CHECK(!rl_gc_ps(1, one, one, one, one, UINT64_C(0x39b0000000000000), 0, &x, &y, &flags));
    CHECK_EQ(flags, 0x82024000u);
}

TEST(gc_cached_float_pairs_preserve_payloads_and_flush_tiny_stores)
{
    uint8_t bytes[] = {0xaa, 0, 0, 0, 1, 0x7f, 0x80, 0, 1, 0xbb};
    CHECK_EQ(rl_gc_psq_read(bytes, 1), UINT64_C(0x36a0000000000000));
    CHECK_EQ(rl_gc_psq_read(bytes, 5), UINT64_C(0x7ff0000020000000));
    rl_gc_psq_write(bytes, 1, UINT64_C(0xb6a0000000000000));
    rl_gc_psq_write(bytes, 5, UINT64_C(0x3ff000001fffffff));
    const uint8_t want[] = {0xaa, 0x80, 0, 0, 0, 0x3f, 0x80, 0, 0, 0xbb};
    CHECK(!memcmp(bytes, want, sizeof want));
}

TEST(gc_run_accesses_outside_the_cached_window_reach_the_machine_in_memory_order)
{
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    uint8_t *mem1 = rl_gc_mem1(m);
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_gc_cpu_write(&c, g_space, 0xC0001000u, 4, be(0x11223344u, 4));
    CHECK(mem1[0x1000] == 0x11 && mem1[0x1003] == 0x44);
    CHECK_EQ(rl_gc_cpu_read(&c, g_space, 0xC0001001u, 2), be(0x2233u, 2));
    rl_gc_cpu_write(&c, g_space, 0xCC006810u, 4, be(0xCAFEF00Du, 4));
    CHECK_EQ(rl_gc_cpu_read(&c, g_space, 0xCC006810u, 4), be(0xCAFEF00Du, 4));
    CHECK_EQ(rl_gc_unmapped(m), 0);
    rl_gc_destroy(m);
}

TEST(gc_run_a_uart_program_halts_and_ends_the_call)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = fns;
    u.name = "gc-test";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    rl_ctx *c = t->ctx;
    CHECK_EQ(rl_call_guest(c, g_space, 0x80003100u), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->pend.code, 0);
    size_t n;
    const uint8_t *b = rl_gc_uart_bytes(m, &n);
    CHECK_EQ(n, 3);
    CHECK(memcmp(b, "ok\r", 3) == 0);
    rl_gc_destroy(m);
}
TEST(gc_run_icbi_unbinds_code_and_rebinds_it_only_over_the_same_bytes)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = fns;
    u.name = "gc-test";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    uint8_t *mem1 = rl_gc_mem1(m);
    mem1[0x3200] = 0x38; /* the bytes the function was lifted from */
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, NULL, 0), 0);
    rl_ctx *c = t->ctx;
    CHECK(rl_dispatch_find(0x80003200u) == leaf);
    /* icbi of a line in the function's extent unbinds it ... */
    rl_ppc_sup(c, g_space, RL_PPC_SUP_ICBI, 0x80003204u, 1);
    CHECK(rl_dispatch_find(0x80003200u) == NULL);
    CHECK(rl_dispatch_find(0x80003100u) == prog);
    /* ... and the next entry binds it again over the same bytes. */
    c->lr = 0x9000;
    c->r[3] = 0;
    CHECK_EQ(rl_call_guest(c, g_space, 0x80003200u), RL_OK);
    CHECK_EQ(c->r[3], 1);
    CHECK(rl_dispatch_find(0x80003200u) == leaf);
    /* Changed bytes are never run as the old lifted code. */
    mem1[0x3203] = 0xFF;
    rl_ppc_sup(c, g_space, RL_PPC_SUP_ICFI, 0, 1);
    CHECK(rl_dispatch_find(0x80003200u) == NULL);
    CHECK(rl_dispatch_find(0x80003100u) == NULL);
    c->r[3] = 0;
    CHECK(rl_call_guest(c, g_space, 0x80003200u) != RL_OK);
    CHECK_EQ(c->r[3], 0);
    rl_gc_destroy(m);
}

static void module_word(rl_gc *m, uint32_t addr, uint32_t value)
{
    uint8_t *p = rl_gc_mem1(m) + (addr - RL_GC_MEM1_CACHED);
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (24 - 8 * i));
}

TEST(gc_run_rel_follows_oslink_unlink_and_reuse)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static const rl_fn_entry entries[] = {{0x80, 8, RL_FN_RANGE, leaf}};
    static const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1, .fns = entries};
    uint32_t base = 0;
    const rl_gc_rel rel = {7, &unit, &base};
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    rl_gc_rel_set(&rel, 1);
    uint32_t a = 0x80018000;
    module_word(m, 0x800030c8, a);
    module_word(m, a, 7);
    module_word(m, a + 12, 2);
    module_word(m, a + 16, 0x4c);
    CHECK(rl_gc_rel_find(a + 0x84) == NULL); /* not linked */
    module_word(m, a + 16, a + 0x4c);
    module_word(m, a + 0x54, a + 0x81);
    module_word(m, a + 0x58, 8);
    CHECK(rl_gc_rel_find(a + 0x84) == leaf);
    CHECK_EQ(base, a);
    CHECK(rl_gc_rel_find(a + 0x88) == NULL);
    CHECK(rl_gc_rel_find(a + 0x82) == NULL);
    module_word(m, 0x800030c8, 0);
    CHECK(rl_gc_rel_find(a + 0x80) == NULL); /* OSUnlink */
    module_word(m, 0x800030c8, a);
    module_word(m, a, 9);     /* same address, different module */
    module_word(m, a + 4, a); /* corrupt cycle must terminate */
    CHECK(rl_gc_rel_find(a + 0x80) == NULL);
    rl_gc_rel_set(NULL, 0);
    rl_gc_destroy(m);
}

/* 0x00000C00 (physical, as the vectors run): adds 2 to r3, returns to LR. */
static uint64_t vec(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[3] += 2;
    return c->lr;
}

static const rl_fn_entry vec_fns[] = {{0x00000C00u, 8, 0, vec}};

TEST(gc_run_traced_code_runs_only_over_the_bytes_it_was_lifted_from)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 1;
    u.fns = vec_fns;
    u.name = "gc-test-traced";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    uint8_t *mem1 = rl_gc_mem1(m);
    /* The bytes the boot trace found at 0xC00: li r11,12 at +4. */
    static const uint8_t bytes[] = {0x7D, 0x70, 0x43, 0xA6, 0x39, 0x60, 0x00, 0x0C};
    const rl_gc_code_region traced[] = {{0x00000C00u, sizeof bytes, bytes}};
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, traced, 1), 0);
    rl_ctx *c = t->ctx;
    /* Before the program writes the vector, the function is unbound and an
     * entry stops as missed code. */
    CHECK(rl_dispatch_find(0x00000C00u) == NULL);
    c->lr = 0x9000;
    c->r[3] = 0;
    CHECK(rl_call_guest(c, g_space, 0x00000C00u) != RL_OK);
    CHECK_EQ(c->r[3], 0);
    /* Once the bytes are there (written through the cached window), it runs,
     * and stays unbound: each entry checks the bytes again. */
    memcpy(mem1 + 0xC00, bytes, sizeof bytes);
    CHECK_EQ(rl_call_guest(c, g_space, 0x00000C00u), RL_OK);
    CHECK_EQ(c->r[3], 2);
    CHECK(rl_dispatch_find(0x00000C00u) == NULL);
    /* A write that changes them, with no icbi, never runs the old code. */
    mem1[0xC07] = 0x0D;
    c->r[3] = 0;
    CHECK(rl_call_guest(c, g_space, 0x00000C00u) != RL_OK);
    CHECK_EQ(c->r[3], 0);
    /* The physical window is MEM1. */
    CHECK_EQ(rl_gc_mem1_offset(0x00000C00u, 4), 0xC00);
    CHECK_EQ(rl_gc_mem1_offset(RL_GC_MEM1_SIZE - 2, 4), -1);
    rl_gc_destroy(m);
}

TEST(gc_run_a_physical_address_runs_the_lifted_code_of_its_cached_alias)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = fns;
    u.name = "gc-test-alias";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, NULL, 0), 0);
    rl_ctx *c = t->ctx;
    c->lr = 0x9000;
    c->r[3] = 5;
    /* 0x3200 with translation off is 0x80003200's bytes. */
    CHECK_EQ(rl_call_guest(c, g_space, 0x00003200u), RL_OK);
    CHECK_EQ(c->r[3], 6);
    CHECK_EQ(rl_gc_run_get_stats()->physical, 1);
    /* Outside MEM1 there is no alias. */
    CHECK(rl_call_guest(c, g_space, 0x01900000u) != RL_OK);
    rl_gc_destroy(m);
}

/* SRR0 and the interrupt count seen by the decrementer vector below. */
static uint64_t g_seen_srr0, g_seen_r3;
static int g_seen, g_seen_ext;

/* The rl_ctx.spr slot of SPR number n. */
static int spr_slot_of(unsigned n)
{
#define X(k, name, num) if ((num) == n) return (k);
    RL_PPC_SPR_SLOTS(X)
#undef X
    return 0;
}

static uint64_t srr0_of(const rl_ctx *c) { return c->spr[spr_slot_of(26)]; }

/* Two guest threads share a CPU. Their scheduler clears MSR[FP] on switching;
 * only the guest's unavailable handler saves the previous owner's FP state. */
struct fp_image {
    uint64_t f0, ps1;
    uint32_t fpscr;
};
static struct fp_image fp_saved[2];
static unsigned fp_owner;

static uint64_t fp_vec(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g_seen_srr0 = srr0_of(c);
    g_seen++;
    fp_saved[fp_owner] = (struct fp_image){c->f[0], c->ps1[0], c->fpscr};
    fp_owner = (unsigned)c->r[3];
    c->f[0] = fp_saved[fp_owner].f0;
    c->ps1[0] = fp_saved[fp_owner].ps1;
    c->fpscr = fp_saved[fp_owner].fpscr;
    c->msr = (uint32_t)c->spr[1] | 0x2000u;
    return g_seen_srr0;
}

static uint64_t fp_use(rl_ctx *c, uint8_t *mem)
{
    if (!(c->msr & 0x2000u)) {
        if (rl_ppc_guard_trap(c, mem, RL_PPC_TRAP_FP_UNAVAILABLE, 0x80003400u, 0x10200420u) != RL_OK)
            return RL_PENDING;
        return 0; /* A guard which fell through would skip the instruction. */
    }
    c->f[1] = c->ps1[1] = c->f[0]; /* ps_merge00 f1,f0,f0 */
    return c->lr;
}

TEST(gc_run_lazy_fp_owner_switch_retries_the_faulting_instruction)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static const rl_fn_entry entries[] = {{0x800u, 4, 0, fp_vec}, {0x80003400u, 4, 0, fp_use}};
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = entries;
    u.name = "gc-test-fp";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, NULL, 0), 0);
    rl_ctx *c = t->ctx;
    c->lr = 0x9000;
    g_seen = 0;
    fp_owner = 0;
    c->f[0] = UINT64_C(0x3fe3333340000000);
    c->ps1[0] = UINT64_C(0x3ff0000000000000);
    c->fpscr = 4;
    fp_saved[1] = (struct fp_image){UINT64_C(0xfff8000000000000), 0, 0};
    for (unsigned i = 0; i < 2; i++) {
        c->r[3] = 1 - i;
        c->msr = 0x8032;
        CHECK_EQ(rl_call_guest(c, g_space, 0x80003400u), RL_OK);
        CHECK_EQ(g_seen, i + 1);
        CHECK_EQ(g_seen_srr0, 0x80003400u);
        CHECK_EQ(c->msr, 0xa032);
        CHECK_EQ(c->f[1], fp_saved[1 - i].f0);
        CHECK_EQ(c->ps1[1], fp_saved[1 - i].f0);
    }
    CHECK_EQ(c->f[0], UINT64_C(0x3fe3333340000000));
    CHECK_EQ(c->ps1[0], UINT64_C(0x3ff0000000000000));
    CHECK_EQ(c->fpscr, 4);
    rl_gc_destroy(m);
}

/* 0x00000900: the decrementer vector: records SRR0 and rfi's back to it. */
static uint64_t dec_vec(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g_seen_srr0 = srr0_of(c);
    g_seen++;
    return g_seen_srr0;
}

/* 0x80003300, shaped as the emitter writes it: 200 cycles with MSR[EE]
 * clear, a sync point (the decrementer fires there but is not taken), then
 * `mtmsr` setting EE with its sync point, then one more instruction (r3 += 1)
 * and a return to LR. The emitter writes an instruction's registers back
 * after its intrinsics, so the intrinsic runs before the new MSR is stored. */
static uint64_t ee_prog(rl_ctx *c, uint8_t *mem)
{
    int64_t budget = c->time.budget;
    budget -= 200;
    if (budget <= 0) {
        c->time.budget = budget;
        if (rl_sync(c, mem, 0x80003300u) != RL_OK)
            return RL_PENDING;
        budget = c->time.budget;
    }
    budget = rl_gc_msr_written_v2(c, budget, c->msr | 0x8000u);
    c->msr |= 0x8000u;
    budget -= 1;
    if (budget <= 0) {
        c->time.budget = budget;
        if (rl_sync(c, mem, 0x80003304u) != RL_OK)
            return RL_PENDING;
        budget = c->time.budget;
    }
    c->r[3] += 1;
    budget -= 1;
    c->time.budget = budget;
    return c->lr;
}

static const rl_fn_entry ee_fns[] = {{0x00000900u, 4, 0, dec_vec}, {0x80003300u, 12, 0, ee_prog}};

TEST(gc_run_an_interrupt_pending_when_mtmsr_sets_ee_is_taken_at_the_next_instruction)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = 2;
    u.fns = ee_fns;
    u.name = "gc-test-ee";
    const rl_unit *list[] = {&u};
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, NULL, 0), 0);
    rl_sched_config cfg = {.slice = 1000000u};
    rl_sched *s = rl_sched_create(&cfg);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k != NULL);
    CHECK_EQ(rl_sched_attach(k, t), 0);
    rl_gc_run_clock(k);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    c->msr = 0x2032u;
    /* DEC = 5: it passes 0 six time base ticks (72 cycles) from now. */
    rl_ppc_sup(c, g_space, RL_PPC_SUP_DEC_WRITE, 5, 1);
    /* End the budget at 100 cycles so the first sync point runs the event. */
    c->time.budget = 100;
    g_seen = 0;
    c->lr = 0x9000;
    c->r[3] = 0;
    CHECK_EQ(rl_call_guest(c, g_space, 0x80003300u), RL_OK);
    CHECK_EQ(g_seen, 1);
    CHECK_EQ(g_seen_srr0, 0x80003304u);
    CHECK_EQ(c->r[3], 1);
    CHECK_EQ(rl_gc_run_get_stats()->irqs, 1);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    rl_gc_destroy(m);
}

/* 0x80003500, shaped as the emitter writes an rfi outside an interrupt entry (libogc's __PPCContextJump in thread
 * context): MSR from SRR1 with EE set, the rfi check, then the block's exit sync at the rfi's target (SRR0), and a
 * return there. 0x80003600: r3 += 1, then a return to LR. */
static uint64_t rfi_prog(rl_ctx *c, uint8_t *mem)
{
    int64_t budget = c->time.budget;
    uint64_t msr = c->spr[spr_slot_of(27)], target = c->spr[spr_slot_of(26)];
    budget = rl_gc_rfi_written(c, budget, msr);
    c->msr = msr;
    budget -= 1;
    if (budget <= 0) {
        c->time.budget = budget;
        if (rl_sync(c, mem, target) != RL_OK)
            return RL_PENDING;
        budget = c->time.budget;
    }
    c->time.budget = budget;
    return target;
}
static uint64_t rfi_target(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[3] += 1;
    c->time.budget -= 1;
    return c->lr;
}
/* The decrementer vector: records SRR0 and r3 (whether the target ran first), then rfi's back. */
static uint64_t dec_vec_r3(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g_seen_srr0 = srr0_of(c);
    g_seen_r3 = c->r[3];
    g_seen++;
    c->msr = c->spr[spr_slot_of(27)]; /* rfi: MSR from SRR1 */
    return g_seen_srr0;
}

static const rl_fn_entry rfi_fns[] = {
    {0x00000900u, 4, 0, dec_vec_r3}, {0x80003500u, 4, 0, rfi_prog}, {0x80003600u, 8, 0, rfi_target}};

static rl_sched_cpu *g_rfi_clock;

/* A budget of n cycles from the clock's present cycle (the cycle is deadline - budget, so both move together). */
static void budget_from_now(rl_ctx *c, int64_t n)
{
    uint64_t now = rl_sched_cycles(g_rfi_clock);
    c->time.deadline = now + (uint64_t)n;
    c->time.budget = n;
}
static void rfi_setup(const rl_fn_entry *entries, uint32_t count, rl_gc **mp, rl_ctx **cp, rl_sched **schedp)
{
    static const rl_guest_desc desc = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&desc, rl_ppc_cpu()), 0);
    rl_units_reset();
    static rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = sizeof(rl_ctx);
    u.fn_count = count;
    u.fns = entries;
    u.name = "gc-test-rfi";
    static const rl_unit *list[1];
    list[0] = &u;
    CHECK_EQ(rl_units_register(list, 1), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    CHECK_EQ(rl_gc_code_init(list, 1, NULL, 0), 0);
    rl_sched_config cfg = {.slice = 1000000u};
    rl_sched *s = rl_sched_create(&cfg);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k != NULL);
    CHECK_EQ(rl_sched_attach(k, t), 0);
    rl_gc_run_clock(k);
    rl_sched_run(k);
    g_rfi_clock = k;
    *mp = m;
    *cp = t->ctx;
    *schedp = s;
}

TEST(gc_run_enabling_a_pending_irq_preserves_the_current_cycle)
{
    rl_gc *m;
    rl_ctx *c;
    rl_sched *s;
    rfi_setup(rfi_fns, 3, &m, &c, &s);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_PE_FINISH);
    rl_gc_write(m, RL_GC_PE_CTRL, 2, 2);
    rl_gc_pe_finish(m);
    budget_from_now(c, 1000000);
    uint64_t before = c->time.deadline - 999983;
    int64_t left = rl_gc_msr_written_v2(c, 999983, 0xa032);
    CHECK_EQ(left, 0);
    CHECK_EQ(c->time.deadline - (uint64_t)left, before);
    budget_from_now(c, 1000000);
    before = c->time.deadline - 999971;
    left = rl_gc_rfi_written(c, 999971, 0xa032);
    CHECK_EQ(left, 0);
    CHECK_EQ(c->time.deadline - (uint64_t)left, before);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    rl_gc_destroy(m);
}

TEST(gc_run_an_interrupt_pending_when_rfi_sets_ee_is_taken_at_its_target)
{
    rl_gc *m;
    rl_ctx *c;
    rl_sched *s;
    rfi_setup(rfi_fns, 3, &m, &c, &s);
    c->msr = 0x2032u;
    /* The decrementer passes 0 well before the rfi: it waits, MSR[EE] clear. */
    rl_ppc_sup(c, g_space, RL_PPC_SUP_DEC_WRITE, 0, 1);
    rl_sched_stall(g_rfi_clock, 1000u);
    budget_from_now(c, 0);
    CHECK_EQ(rl_sync(c, g_space, 0x80003500u), RL_OK);
    CHECK_EQ(g_seen, 0); /* waiting: MSR[EE] is clear */
    budget_from_now(c, 1000);
    c->spr[spr_slot_of(26)] = 0x80003600u;
    c->spr[spr_slot_of(27)] = 0xa032u;
    g_seen = 0;
    c->lr = 0x9000;
    c->r[3] = 0;
    CHECK_EQ(rl_call_guest(c, g_space, 0x80003500u), RL_OK);
    CHECK_EQ(g_seen, 1);
    CHECK_EQ(g_seen_srr0, 0x80003600u); /* at the rfi's target, not after the rfi */
    CHECK_EQ(g_seen_r3, 0);              /* before the target's first instruction */
    CHECK_EQ(c->r[3], 1);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    rl_gc_destroy(m);
}

/* 0x00000500: the external vector clears the PI mask (its source stays raised) and records r3, then rfi's back. */
static uint64_t ext_vec(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_gc_write(rl_gc_run_machine(), RL_GC_PI_INTMR, 4, 0);
    g_seen_ext++;
    c->msr = c->spr[spr_slot_of(27)];
    return srr0_of(c);
}
/* 0x80003700: r3 += 1 and a return to LR; the interrupts arrive at its first sync point. */
static uint64_t chain_prog(rl_ctx *c, uint8_t *mem)
{
    int64_t budget = c->time.budget - 1;
    if (budget <= 0) {
        c->time.budget = budget;
        if (rl_sync(c, mem, 0x80003704u) != RL_OK)
            return RL_PENDING;
        budget = c->time.budget;
    }
    c->r[3] += 1;
    c->time.budget = budget - 1;
    return c->lr;
}
static const rl_fn_entry chain_fns[] = {
    {0x00000500u, 4, 0, ext_vec}, {0x00000900u, 4, 0, dec_vec_r3}, {0x80003700u, 8, 0, chain_prog}};

TEST(gc_run_an_interrupt_still_pending_when_a_handler_returns_is_taken_before_the_next_instruction)
{
    rl_gc *m;
    rl_ctx *c;
    rl_sched *s;
    rfi_setup(chain_fns, 3, &m, &c, &s);
    const uint64_t tbc = RL_GC_CPU_HZ / (RL_GC_BUS_HZ / 4u);
    c->msr = 0xa032u;
    /* A display interrupt raised and the decrementer past 0, both when the program's first sync point runs: the
     * external one is taken first; when its handler returns to 0x80003704 with EE set, the decrementer's goes in at
     * once, with SRR0 0x80003704, before the instruction there runs. */
    rl_gc_set_now(m, 0);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_VI);
    rl_gc_write(m, RL_GC_VI_HTR0_LO, 2, 429u);
    rl_gc_write(m, RL_GC_VI_DI0, 4, 0x10000000u | 263u << 16 | 430u);
    rl_ppc_sup(c, g_space, RL_PPC_SUP_DEC_WRITE, 0x80000000u, 1);
    rl_sched_stall(g_rfi_clock, 600u * RL_GC_VI_HALF_LINE * tbc);
    rl_ppc_sup(c, g_space, RL_PPC_SUP_DEC_WRITE, 0, 1);
    rl_sched_stall(g_rfi_clock, 1000u);
    budget_from_now(c, 1);
    g_seen = g_seen_ext = 0;
    c->lr = 0x9000;
    c->r[3] = 0;
    CHECK_EQ(rl_call_guest(c, g_space, 0x80003700u), RL_OK);
    CHECK_EQ(g_seen_ext, 1);
    CHECK_EQ(g_seen, 1);
    CHECK_EQ(g_seen_srr0, 0x80003704u);
    CHECK_EQ(g_seen_r3, 0);
    CHECK_EQ(c->r[3], 1);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    rl_gc_destroy(m);
}

static int64_t switch_rfi_budget;
static bool switch_masked, switch_via_bl, switch_nested;
static uint64_t switch_dec_to, switch_bl_ra;

static uint64_t switch_ext_vec(rl_ctx *c, uint8_t *mem)
{
    rl_gc_write(rl_gc_run_machine(), RL_GC_PI_INTMR, 4, 0);
    g_seen_ext++;
    if (switch_nested) {
        uint32_t enabled = c->msr | 0x8000u;
        budget_from_now(c, 1);
        int64_t left = rl_gc_msr_written_v2(c, 1, enabled);
        c->msr = enabled;
        c->time.budget = left - 1;
        if (rl_sync(c, mem, 0x504) != RL_OK)
            return RL_PENDING;
        c->r[6]++; /* a nested context switch must abandon this continuation */
    }
    c->spr[spr_slot_of(26)] = 0x80003600u;
    if (switch_masked)
        c->spr[spr_slot_of(27)] &= ~0x8000u;
    budget_from_now(c, switch_rfi_budget);
    uint64_t to = rfi_prog(c, mem);
    if (!switch_via_bl)
        return to;
    /* The emitted BL caller tests the raw callee result before falling
     * through. A tagged close must propagate even when SRR0 equals its RA. */
    if (to != switch_bl_ra)
        return rl_ppc_ret_elsewhere(c, to, 0x500);
    c->r[5]++;
    return srr0_of(c);
}

static uint64_t switch_dec_vec(rl_ctx *c, uint8_t *mem)
{
    g_seen_srr0 = srr0_of(c);
    g_seen_r3 = c->r[3];
    g_seen++;
    c->spr[spr_slot_of(26)] = switch_dec_to;
    return rfi_prog(c, mem);
}

static uint64_t switch_target_a(rl_ctx *c, uint8_t *mem)
{
    c->r[4] = 1;
    return rfi_target(c, mem);
}

static uint64_t switch_target_c(rl_ctx *c, uint8_t *mem)
{
    c->r[4] = 2;
    return rfi_target(c, mem);
}

TEST(gc_run_rfi_redirect_takes_pending_irq_before_the_new_target)
{
    static const rl_fn_entry switch_fns[] = {
        {0x500, 4, 0, switch_ext_vec}, {0x900, 4, 0, switch_dec_vec},
        {0x80003600, 8, 0, rfi_target}, {0x80003700, 8, 0, chain_prog},
        {0x80003704, 4, 0, switch_target_a}, {0x80003800, 4, 0, switch_target_c}
    };
    for (unsigned scenario = 0; scenario < 8; scenario++) {
        rl_gc *m;
        rl_ctx *c;
        rl_sched *s;
        rfi_setup(switch_fns, 6, &m, &c, &s);
        switch_rfi_budget = scenario == 0 || scenario == 6 ? 1 : 17;
        switch_masked = scenario == 4;
        switch_via_bl = scenario == 5 || scenario == 6;
        switch_nested = scenario == 7;
        switch_bl_ra = scenario == 5 ? 0x80003600 : 0x80003800;
        switch_dec_to = scenario == 2 || scenario == 7 ? 0x80003800 :
                        scenario == 3 ? 0x80003704 : 0x80003600;
        rl_ppc_sup(c, g_space, RL_PPC_SUP_DEC_WRITE, 0, 1);
        rl_sched_stall(g_rfi_clock, 1000);
        rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_PE_FINISH);
        rl_gc_write(m, RL_GC_PE_CTRL, 2, 2);
        rl_gc_pe_finish(m);
        c->msr = 0xa032;
        c->lr = 0x9000;
        c->r[3] = 0;
        g_seen = g_seen_ext = 0;
        budget_from_now(c, 1);
        CHECK_EQ(rl_call_guest(c, g_space, 0x80003700), RL_OK);
        CHECK_EQ(g_seen_ext, 1);
        CHECK_EQ(g_seen, switch_masked ? 0 : 1);
        if (!switch_masked) {
            CHECK_EQ(g_seen_srr0, switch_nested ? 0x504 : 0x80003600);
            CHECK_EQ(g_seen_r3, 0);
        }
        CHECK_EQ(c->r[3], 1);
        CHECK_EQ(c->r[4], scenario == 2 || scenario == 7 ? 2 : scenario == 3 ? 1 : 0);
        CHECK_EQ(c->r[5], 0);
        CHECK_EQ(c->r[6], 0);
        rl_gc_run_clock(NULL);
        rl_sched_destroy(s);
        rl_gc_destroy(m);
    }
}

static unsigned level_returns;
static uintptr_t level_low, level_high;

static uint64_t level_vec(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    volatile uint8_t marker = 0;
    uintptr_t here = (uintptr_t)&marker;
    if (here < level_low) level_low = here;
    if (here > level_high) level_high = here;
    if (++level_returns == 2048)
        rl_gc_write(rl_gc_run_machine(), RL_GC_PE_CTRL, 2, 10);
    uint64_t target = srr0_of(c);
    uint32_t msr = c->spr[spr_slot_of(27)];
    /* Match an emitted RFI at a spent budget: intrinsic, MSR store, Tick,
     * then the ordinary exit Sync before the lifted return. */
    budget_from_now(c, 0);
    int64_t budget = rl_gc_rfi_written(c, 0, msr);
    c->msr = msr;
    c->time.budget = budget - 1;
    if (rl_sync(c, mem, target) != RL_OK)
        return RL_PENDING;
    return target;
}

TEST(gc_run_a_level_irq_reentered_after_rfi_does_not_grow_the_host_stack)
{
    static const rl_fn_entry level_fns[] = {{0x500, 4, 0, level_vec}};
    rl_gc *m;
    rl_ctx *c;
    rl_sched *s;
    rfi_setup(level_fns, 1, &m, &c, &s);
    level_returns = 0;
    level_low = UINTPTR_MAX;
    level_high = 0;
    c->msr = 0xa032;
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_PE_FINISH);
    rl_gc_write(m, RL_GC_PE_CTRL, 2, 2);
    rl_gc_pe_finish(m);
    CHECK_EQ(rl_gc_irq(c, g_space, 0x80003704), RL_NO_IRQ);
    CHECK_EQ(level_returns, 2048);
    CHECK_EQ(c->pc, 0x80003704);
    CHECK(level_high - level_low < 4096);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    rl_gc_destroy(m);
}

static void bad_supervisor(void)
{
    rl_gc_run_attach(rl_gc_create());
    rl_ctx c = {0};
    rl_ppc_sup(&c, g_space, 999, 0, 1);
}

TEST(gc_run_stop_report)
{
    check_stop_report(bad_supervisor, "gc", "unknown supervisor operation 999");
}

TEST(gc_run_the_decrementer_and_time_base_count_at_the_bus_clock_over_four)
{
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    rl_ctx c;
    memset(&c, 0, sizeof c);
    rl_ppc_sup(&c, g_space, RL_PPC_SUP_TBU_WRITE, 0x12, 1);
    rl_ppc_sup(&c, g_space, RL_PPC_SUP_TBL_WRITE, 0, 1);
    uint64_t tb = rl_ppc_timebase(&c);
    CHECK(tb >> 32 == 0x12);
    CHECK((uint32_t)tb < 40500000u); /* under a second since the write */
    rl_ppc_sup(&c, g_space, RL_PPC_SUP_DEC_WRITE, 0x7FFFFFFF, 1);
    uint32_t d = (uint32_t)rl_ppc_sup(&c, g_space, RL_PPC_SUP_DEC_READ, 0, 1);
    CHECK(d <= 0x7FFFFFFFu && d > 0x7FFFFFFFu - 40500000u);
    CHECK_EQ(rl_ppc_sup(&c, g_space, RL_PPC_SUP_WPAR_READ, 0x0C008001u, 1), 0x0C008000u);
    CHECK_EQ(rl_ppc_sup(&c, g_space, RL_PPC_SUP_DEC_READ, 0, 0), 0);
    rl_gc_destroy(m);
}
TEST(gc_run_the_idle_loop_waits_to_the_next_display_interrupt_line)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    rl_sched_config cfg = {.slice = 1000000u};
    rl_sched *s = rl_sched_create(&cfg);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k != NULL);
    CHECK_EQ(rl_sched_attach(k, t), 0);
    rl_gc_run_clock(k);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    const uint64_t tbc = RL_GC_CPU_HZ / (RL_GC_BUS_HZ / 4u);
    /* libogc's display interrupts (half lines 525 and 0 of the frame), the VI's source unmasked, EE on. */
    rl_gc_set_now(m, 0);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_VI);
    rl_gc_write(m, RL_GC_VI_HTR0_LO, 2, 429u);
    rl_gc_write(m, RL_GC_VI_DI0, 4, 0x10000000u | 263u << 16 | 430u);
    rl_gc_write(m, RL_GC_VI_DI0 + 4u, 4, 0x10000000u | 1u << 16 | 1u);
    rl_ppc_sup(c, g_space, RL_PPC_SUP_DEC_WRITE, 0x80000000u, 1); /* the decrementer is off */
    c->msr = 0x2032u | 0x8000u;
    c->pc = 0x80003100u;
    /* Idle from 100,000 ticks in: it wakes at half line 525 (675,675), not a field later (775,675). */
    rl_sched_stall(k, 100000u * tbc);
    CHECK_EQ(rl_gc_halt(c, g_space), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(rl_sched_cycles(k) / tbc, 525u * RL_GC_VI_HALF_LINE);
    CHECK(rl_gc_external(m));
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    rl_gc_destroy(m);
}

static uint64_t g_ios_due;
static uint64_t ios_next(void *user) { (void)user; return g_ios_due; }

TEST(wii_run_the_idle_loop_wakes_when_the_next_ios_reply_is_due)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create_model(RL_GC_WII);
    rl_gc_run_attach(m);
    rl_sched_config cfg = {.slice = 1000000u};
    rl_sched *s = rl_sched_create(&cfg);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k != NULL);
    CHECK_EQ(rl_sched_attach(k, t), 0);
    rl_gc_run_clock(k);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    const uint64_t tbc = RL_WII_CPU_HZ / (RL_WII_BUS_HZ / 4u);
    rl_gc_set_now(m, 0);
    /* No display interrupt, the decrementer off: only an IOS reply 4000 ticks out can end the wait. */
    rl_ppc_sup(c, g_space, RL_PPC_SUP_DEC_WRITE, 0x80000000u, 1);
    rl_gc_ipc_bind_next(m, NULL, ios_next);
    g_ios_due = 4000;
    c->msr = 0x2032u | 0x8000u;
    c->pc = 0x80003100u;
    CHECK_EQ(rl_gc_halt(c, g_space), RL_PENDING);
    CHECK_EQ(rl_sched_cycles(k) / tbc, 4000u);
    rl_gc_ipc_bind_next(m, NULL, NULL);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    rl_gc_destroy(m);
}

TEST(gc_run_the_idle_loop_ends_the_budget_when_an_interrupt_is_already_raised)
{
    static const rl_guest_desc guest = {.name = "gc-test", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    CHECK_EQ(rl_core_init(&guest, rl_ppc_cpu()), 0);
    struct rl_thread *t = rl_thread_alloc();
    rl_thread_bind(t);
    rl_gc *m = rl_gc_create();
    rl_gc_run_attach(m);
    rl_sched_config cfg = {.slice = 1000000u};
    rl_sched *s = rl_sched_create(&cfg);
    rl_sched_cpu *k = rl_sched_add_cpu(s, 1);
    CHECK(k != NULL);
    CHECK_EQ(rl_sched_attach(k, t), 0);
    rl_gc_run_clock(k);
    rl_sched_run(k);
    rl_ctx *c = t->ctx;
    const uint64_t tbc = RL_GC_CPU_HZ / (RL_GC_BUS_HZ / 4u);
    rl_gc_set_now(m, 0);
    rl_gc_write(m, RL_GC_PI_INTMR, 4, RL_GC_PI_VI);
    rl_gc_write(m, RL_GC_VI_HTR0_LO, 2, 429u);
    rl_gc_write(m, RL_GC_VI_DI0, 4, 0x10000000u | 263u << 16 | 430u);
    rl_ppc_sup(c, g_space, RL_PPC_SUP_DEC_WRITE, 0x80000000u, 1);
    c->msr = 0x2032u | 0x8000u;
    c->pc = 0x80003100u;
    /* The first pass waits to the display interrupt. Entered again with it raised (as a device the guest
     * wrote a moment ago, such as a Hollywood IPC reply, raises one), the loop must not spin out the rest
     * of its budget: the next sync point takes the interrupt. */
    rl_sched_stall(k, 100000u * tbc);
    CHECK_EQ(rl_gc_halt(c, g_space), RL_PENDING);
    CHECK(rl_gc_external(m));
    /* A sync point gave the thread a budget that reaches past now. */
    uint64_t before = rl_sched_cycles(k);
    c->time.deadline = before + 100000u;
    c->time.budget = 100000;
    CHECK_EQ(rl_sched_cycles(k), before);
    CHECK_EQ(rl_gc_halt(c, g_space), RL_PENDING);
    CHECK_EQ(c->pend.kind, RL_PEND_REDIRECT);
    CHECK_EQ(rl_sched_cycles(k), before);
    CHECK(c->time.budget <= 0);
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    rl_gc_destroy(m);
}