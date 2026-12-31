/**
 * @file test_core.c
 * @brief The core alone, driven through a fake guest and a fake CPU that
 * resemble no real layer: 8 KiB guest pages, a 32-bit address space, a 40.5
 * MHz clock, big-endian data, a 2-byte code granule and a small context
 * whose common block is not at the end. This binary links only the core.
 */
#include "runner.h"
#include "stop_report.h"
#include "vkdev.h"

static void exhaust_extensions(void)
{
    for (unsigned i = 0; i < 100; i++)
        rl_vkdev_want_instance_ext("test", "VK_TEST_stop");
}

TEST(core_vulkan_extension_limit_reports_stop)
{
    check_stop_report(exhaust_extensions, "vulkan", "test asked for the instance extension VK_TEST_stop");
}
#include "hostlib.h"
#include "capture.h"

#include "crash.h"

#include <dirent.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <dlfcn.h>
#include <link.h>
#include <sys/resource.h>
#endif
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#else
#include <sys/mman.h>
#endif
#include <sys/stat.h>
#include <unistd.h>

/** @brief The fake CPU's context. */
struct rl_ctx {
    /** @brief Sixteen 32-bit registers. */
    uint32_t r[16];
    /** @brief Target of the current indirect transfer. */
    uint32_t pc;
    /** @brief Set by ctx_init. */
    uint32_t init_mark;
    /** @brief The core's block. */
    rl_ctx_common k;
    /** @brief Something after the block, so a wrong offset shows. */
    uint64_t tail;
};

static int g_binds;

static void fake_init(rl_ctx *c) { c->init_mark = 0x5EED; }
static void fake_bind(rl_ctx *c) { (void)c; g_binds++; }
static void fake_describe(const rl_ctx *c, char *buf, size_t n) { snprintf(buf, n, "r15 0x%x", c->r[15]); }
static uint64_t fake_call_site(const rl_ctx *c) { return c->r[14] - 2u; }

static const rl_cpu_desc fake_cpu = {
    .name = "fake",
    .ctx_size = sizeof(struct rl_ctx),
    .ctx_align = 8,
    .common_offset = offsetof(struct rl_ctx, k),
    .code_shift = 1,
    .big_endian = true,
    .ctx_init = fake_init,
    .bind = fake_bind,
    .describe = fake_describe,
    .call_site = fake_call_site,
};

static const rl_guest_desc fake_guest = {
    .name = "fake",
    .page_size = 0x2000,
    .address_bits = 32,
    .tick_hz = 40500000,
};

/** @brief Starts the core with the fake descriptors and reserves a 32-bit space. */
static int boot(rl_vm *vm)
{
    if (rl_core_init(&fake_guest, &fake_cpu) != 0 || rl_vm_init(vm, 32, 0) != 0)
        return -1;
    rl_set_mem_base(vm->base);
    rl_fault_install(vm);
    return 0;
}

/** @brief Starts capturing stderr into a pipe; returns the saved fd. */
static int capture_begin(int fds[2])
{
    fflush(stderr);
    if (pipe(fds) != 0)
        return -1;
    int saved = dup(2);
    dup2(fds[1], 2);
    return saved;
}

/** @brief Stops capturing, restores stderr and reads what was written into buf. */
static void capture_end(int fds[2], int saved, char *buf, size_t n)
{
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    close(fds[1]);
    size_t len = 0;
    while (len + 1 < n) {
        ssize_t got = read(fds[0], buf + len, n - 1 - len);
        if (got <= 0)
            break;
        len += (size_t)got;
    }
    buf[len] = 0;
    close(fds[0]);
}

static int count_of(const char *hay, const char *needle)
{
    int n = 0;
    for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle))
        n++;
    return n;
}

/** @brief Makes a fresh report folder under TMPDIR and points stop reports at it. */
static void report_dir(char *dir, size_t n)
{
    snprintf(dir, n, "%s/relift-report-XXXXXX", t_tmpdir());
    if (!mkdtemp(dir))
        dir[0] = 0;
    rl_report_set_dir(dir);
}

/** @brief Removes the report folder report_dir made, with the files in it, and points stop reports nowhere. */
static void report_dir_done(const char *dir)
{
    rl_report_set_dir("");
    DIR *d = dir[0] ? opendir(dir) : NULL;
    if (!d)
        return;
    struct dirent *e;
    char path[1024];
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        unlink(path);
    }
    closedir(d);
    rmdir(dir);
}

TEST(core_needs_descriptors)
{
    rl_vm vm;
    CHECK(rl_core_cpu() == NULL);
    CHECK_EQ(rl_vm_init(&vm, 32, 0), -1);
    CHECK(rl_thread_alloc() == NULL);
    CHECK_EQ(rl_units_register(NULL, 0), -1);
    rl_guest_desc g = fake_guest;
    g.page_size = 0x3000;
    CHECK_EQ(rl_core_init(&g, &fake_cpu), -1);
    g = fake_guest;
    g.tick_hz = 0;
    CHECK_EQ(rl_core_init(&g, &fake_cpu), -1);
    rl_cpu_desc cpu = fake_cpu;
    cpu.common_offset = (uint32_t)sizeof(struct rl_ctx) - 8;
    CHECK_EQ(rl_core_init(&fake_guest, &cpu), -1);
    cpu = fake_cpu;
    cpu.ctx_align = 4;
    CHECK_EQ(rl_core_init(&fake_guest, &cpu), -1);
    CHECK(rl_core_cpu() == NULL);
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK(rl_core_guest() == &fake_guest);
}

TEST(core_vm_uses_the_guest_page_and_width)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    CHECK_EQ(vm.size, 1ull << 32);
    CHECK_EQ(vm.guest_page, 0x2000);
    CHECK(vm.host_page >= 0x2000);
    CHECK_EQ(rl_vm_set(&vm, 0x10000, 0x1000, RL_VM_RW, 0, RL_VM_FRESH), -1);
    CHECK_EQ(rl_vm_set(&vm, 0x11000, 0x2000, RL_VM_RW, 0, RL_VM_FRESH), -1);
    CHECK_EQ(rl_vm_set(&vm, 0xFFFFE000ull, 0x2000, RL_VM_RW, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, 0xFFFFE000ull, 0x4000, RL_VM_RW, 1, RL_VM_FRESH), -1);
    CHECK(!t_write(0xFFFFFFFFull, 7).faulted);
    CHECK_EQ(rl_vm_query(&vm, 0xFFFFE123ull).tag, 1);
    rl_vm wide;
    CHECK_EQ(rl_vm_init(&wide, 33, 0), -1);
    rl_vm_destroy(&vm);
}

TEST(core_faults_report_guest_addresses)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    uint64_t hp = vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, 4 * hp, hp, RL_VM_R, 0, RL_VM_FRESH), 0);
    CHECK(!t_read(4 * hp + 5).faulted);
    t_probe p = t_write(4 * hp + 5, 1);
    CHECK(p.faulted);
    CHECK_EQ(p.addr, 4 * hp + 5);
    CHECK_EQ(rl_vm_set(&vm, 4 * hp, hp, RL_VM_RW, 0, RL_VM_KEEP), 0);
    CHECK(!t_write(4 * hp + 5, 1).faulted);
    CHECK_EQ(rl_vm_set(&vm, 4 * hp, hp, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    p = t_read(4 * hp + 9);
    CHECK(p.faulted);
    CHECK_EQ(p.addr, 4 * hp + 9);
    rl_vm_destroy(&vm);
}

static int g_exec_hook_calls;

static bool exec_hook(const rl_fault *f)
{
    (void)f;
    /* a hook that takes every fault on its page, as the GPU layer's watch does: the second call lets it go */
    return ++g_exec_hook_calls == 1;
}

/**
 * Guest memory is never executed (the code is lifted): an instruction fetch from it is a host bug, not a guest
 * access. The hooks never see it, so none can take it for a write and retry it forever; it reaches the catch (in a
 * run, the crash report) with its guest address.
 */
TEST(core_an_instruction_fetch_from_guest_memory_skips_the_hooks)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    uint64_t hp = vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, 4 * hp, hp, RL_VM_RW, 0, RL_VM_FRESH), 0);
    g_exec_hook_calls = 0;
    rl_fault_set_hook(exec_hook);
    rl_fault_catch fc;
    rl_fault_catch *prev = rl_fault_arm(&fc);
    bool faulted = false;
    if (RL_FAULT_SETJMP(fc.jb) == 0) {
        void (*fn)(void) = (void (*)(void))(uintptr_t)(t_mem() + 4 * hp);
        fn();
    } else {
        faulted = true;
    }
    rl_fault_disarm(prev);
    rl_fault_set_hook(NULL);
    CHECK(faulted);
    CHECK_EQ(fc.fault.guest_addr, 4 * hp);
    CHECK_EQ(g_exec_hook_calls, 0);
    if (rl_fault_reports_exec_access())
        CHECK_EQ(fc.fault.access, RL_FAULT_ACCESS_EXEC);
    rl_vm_destroy(&vm);
}

/** A corrupted value is found wherever else readable guest memory holds it, 8-byte aligned, and nowhere unreadable. */
TEST(core_fault_finds_every_readable_copy_of_a_word)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x100000, 0x10000, RL_VM_RW, 0, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x200000, 0x10000, RL_VM_RW, 0, RL_VM_FRESH), 0);
    const uint64_t v = 0x0300010000010000ull;
    memcpy(vm.base + 0x100008, &v, 8);
    memcpy(vm.base + 0x10fff8, &v, 8);
    memcpy(vm.base + 0x200100, &v, 8);
    memcpy(vm.base + 0x200204, &v, 8);
    CHECK_EQ(rl_vm_set(&vm, 0x200000, 0x10000, RL_VM_NONE, 0, RL_VM_KEEP), 0);
    uint64_t at[4];
    CHECK_EQ(rl_fault_find_word(v, at, 4), 2);
    CHECK_EQ(at[0], 0x100008);
    CHECK_EQ(at[1], 0x10fff8);
    rl_vm_destroy(&vm);
}

TEST(core_permissions_are_its_own_encoding)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    uint64_t hp = vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, 2 * hp, hp, RL_VM_X, 0, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_host_prot(&vm, 2 * hp), PROT_NONE);
    CHECK_EQ(rl_vm_set(&vm, 2 * hp, hp, RL_VM_RX, 0, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_host_prot(&vm, 2 * hp), PROT_READ);
    CHECK_EQ(rl_vm_set(&vm, 2 * hp, hp, RL_VM_W, 0, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_host_prot(&vm, 2 * hp), PROT_READ | PROT_WRITE);
    CHECK_EQ(rl_vm_set(&vm, 2 * hp, hp, 1u | 2u | 4u, 0, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_host_prot(&vm, 2 * hp), PROT_NONE);
    rl_vm_destroy(&vm);
}

TEST(vm_block_map_coalesces)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x10000, RL_VM_RW, 5, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x24000, 0x2000, RL_VM_R, 5, RL_VM_KEEP), 0);
    CHECK_EQ(vm.count, 5);
    CHECK_EQ(rl_vm_set(&vm, 0x24000, 0x2000, RL_VM_RW, 5, RL_VM_KEEP), 0);
    CHECK_EQ(vm.count, 3);
    rl_vm_block b = rl_vm_query(&vm, 0x2FFFF);
    CHECK_EQ(b.addr, 0x20000);
    CHECK_EQ(b.size, 0x10000);
    CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x10000, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    CHECK_EQ(vm.count, 1);
    CHECK_EQ(rl_vm_set(&vm, 0x20001, 0x2000, RL_VM_R, 0, RL_VM_KEEP), -1);
    rl_vm_destroy(&vm);
}

TEST(capture_tool_is_seen_from_renderdocs_layer_variable)
{
    const char *was = getenv("ENABLE_VULKAN_RENDERDOC_CAPTURE");
    unsetenv("ENABLE_VULKAN_RENDERDOC_CAPTURE");
    static const char *const rd[] = { "librenderdoc.so", NULL };
    CHECK_EQ(rl_capture_tool(), rl_hostlib_loaded(rd) != NULL);
    setenv("ENABLE_VULKAN_RENDERDOC_CAPTURE", "1", 1);
    CHECK(rl_capture_tool());
    if (was)
        setenv("ENABLE_VULKAN_RENDERDOC_CAPTURE", was, 1);
    else
        unsetenv("ENABLE_VULKAN_RENDERDOC_CAPTURE");
}

TEST(vm_keeps_the_ranges_of_recent_map_changes)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    uint64_t gen = vm.map_gen;
    CHECK(!rl_vm_changed_since(&vm, gen, 0x100000, 0x10000));
    CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x10000, RL_VM_RW, 5, RL_VM_FRESH), 0);
    CHECK(rl_vm_changed_since(&vm, gen, 0x2c000, 0x8000));
    CHECK(!rl_vm_changed_since(&vm, gen, 0x30000, 0x8000));
    CHECK(!rl_vm_changed_since(&vm, gen, 0x10000, 0x10000));
    gen = vm.map_gen;
    for (uint32_t i = 0; i < RL_VM_CHANGES; i++)
        CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x4000, (i & 1) ? RL_VM_R : RL_VM_RW, 5, RL_VM_KEEP), 0);
    CHECK(!rl_vm_changed_since(&vm, gen, 0x40000, 0x4000));
    CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x4000, RL_VM_RW, 5, RL_VM_KEEP), 0);
    /* More changes than the ring holds: every range counts as changed. */
    CHECK(rl_vm_changed_since(&vm, gen, 0x40000, 0x4000));
    rl_vm_destroy(&vm);
}

TEST(vm_region_changes_answer_past_the_ring_only_where_a_change_was)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    setenv("RELIFT_VM_REGION_CHANGES", "1", 1);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    unsetenv("RELIFT_VM_REGION_CHANGES");
    CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x10000, RL_VM_RW, 5, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x800000, 0x10000, RL_VM_RW, 5, RL_VM_FRESH), 0);
    uint64_t gen = vm.map_gen;
    for (uint32_t i = 0; i <= RL_VM_CHANGES; i++)
        CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x4000, (i & 1) ? RL_VM_R : RL_VM_RW, 5, RL_VM_KEEP), 0);
    CHECK(!rl_vm_changed_since(&vm, gen, 0x400000, 0x4000));
    CHECK(rl_vm_changed_since(&vm, gen, 0x100000, 0x4000));
    CHECK(rl_vm_changed_since(&vm, gen, 0x1f0000, 0x20000));
    CHECK(!rl_vm_changed_since(&vm, gen, 0x200000, 0x20000));
    uint64_t later = vm.map_gen;
    for (uint32_t i = 0; i <= RL_VM_CHANGES; i++)
        CHECK_EQ(rl_vm_set(&vm, 0x800000, 0x4000, (i & 1) ? RL_VM_R : RL_VM_RW, 5, RL_VM_KEEP), 0);
    CHECK(!rl_vm_changed_since(&vm, later, 0x20000, 0x4000));
    CHECK(rl_vm_changed_since(&vm, later, 0x800000, 0x1000));
    rl_vm_destroy(&vm);
}

/** @brief Collects the ranges rl_vm_changes_since names (up to 8). */
typedef struct changed_parts {
    uint64_t a[8], n[8];
    uint32_t count;
} changed_parts;

static void note_part(void *user, uint64_t addr, uint64_t size)
{
    changed_parts *p = user;
    if (p->count < 8) {
        p->a[p->count] = addr;
        p->n[p->count] = size;
    }
    p->count++;
}

static rl_vm *observed_vm;
static uint64_t observed_gen;

static void observe_before_map(uint64_t addr, uint64_t size, int content)
{
    (void)content;
    rl_vm_changed_since_at(observed_vm, 0, addr, size, &observed_gen);
}

static void map_done(void) { }
static const rl_vm_change_hook observe_map = { observe_before_map, map_done };

#if defined(__linux__)
TEST(vm_failed_host_protection_preserves_the_interval)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    uint64_t page = vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, page, page * 2, RL_VM_RW, 5, RL_VM_FRESH), 0);
    uint64_t gen = vm.map_gen;
    CHECK_EQ(munmap(vm.base + page * 2, page), 0);
    CHECK_EQ(rl_vm_set(&vm, page, page * 2, RL_VM_R, 8, RL_VM_KEEP), -1);
    rl_vm_block b = rl_vm_query(&vm, page);
    CHECK_EQ(b.perm, RL_VM_RW);
    CHECK_EQ(b.tag, 5);
    CHECK_EQ(b.size, page * 2);
    CHECK_EQ(vm.map_gen, gen);
    vm.base[page] = 1;
    rl_vm_destroy(&vm);
}
#endif

TEST(vm_shared_ranges_validate_offsets_before_replacing_existing_memory)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    uint64_t page = vm.host_page, old = 8 * page, a = 10 * page, b = 14 * page;
    rl_shm shm;
    CHECK_EQ(rl_shm_create(&shm, 3 * page), 0);
    CHECK_EQ(rl_vm_set(&vm, old, page, RL_VM_RW, 5, RL_VM_FRESH), 0);
    vm.base[old] = 0x13;
    uint64_t gen = vm.map_gen;
    CHECK_EQ(rl_vm_map_shm_range(&vm, old, page, &shm, 1), -1);
    CHECK_EQ(rl_vm_map_shm_range(&vm, old, page, &shm, 3 * page), -1);
    CHECK_EQ(rl_vm_map_shm_range(&vm, old, 2 * page, &shm, 2 * page), -1);
    CHECK_EQ(rl_vm_map_shm_range(&vm, old, page, &shm, UINT64_MAX & ~(page - 1)), -1);
    CHECK_EQ(vm.map_gen, gen);
    CHECK_EQ(rl_vm_query(&vm, old).tag, 5);
    CHECK_EQ(vm.base[old], 0x13);
    shm.host[page] = 0x41;
    shm.host[2 * page] = 0x82;
    CHECK_EQ(rl_vm_map_shm_range(&vm, a, 2 * page, &shm, page), 0);
    CHECK(rl_vm_changed_since(&vm, gen, a, 2 * page));
    CHECK_EQ(rl_vm_map_shm_range(&vm, b, page, &shm, 2 * page), 0);
    CHECK_EQ(rl_vm_set(&vm, a, 2 * page, RL_VM_RW, 1, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_set(&vm, b, page, RL_VM_RW, 1, RL_VM_KEEP), 0);
    CHECK_EQ(vm.base[a], 0x41);
    CHECK_EQ(vm.base[a + page], 0x82);
    CHECK_EQ(vm.base[b], 0x82);
    vm.base[b] = 0x2a;
    CHECK_EQ(vm.base[a + page], 0x2a);
    CHECK_EQ(vm.base[a], 0x41);
    CHECK_EQ(shm.host[0], 0);
    CHECK_EQ(rl_vm_set(&vm, b, page, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    CHECK_EQ(vm.base[a + page], 0x2a);
    rl_shm_destroy(&shm);
    rl_vm_destroy(&vm);
}

TEST(vm_publishes_changes_after_host_protection_and_remapping)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    observed_vm = &vm;
    vm.change_hook = &observe_map;
    CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x10000, RL_VM_RW, 5, RL_VM_FRESH), 0);
    CHECK(rl_vm_changed_since(&vm, observed_gen, 0x20000, 0x10000));
    rl_shm shm;
    CHECK_EQ(rl_shm_create(&shm, 0x10000), 0);
    CHECK_EQ(rl_vm_map_shm(&vm, 0x20000, 0x10000, &shm), 0);
    CHECK(rl_vm_changed_since(&vm, observed_gen, 0x20000, 0x10000));
    rl_shm_destroy(&shm);
    rl_vm_destroy(&vm);
}

TEST(vm_publishes_file_and_fd_ranges_only_on_success)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    uint64_t gen = vm.map_gen, at;
    char path[1024];
    snprintf(path, sizeof path, "%s/rl-map-XXXXXX", t_tmpdir());
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    unlink(path);
    CHECK_EQ(ftruncate(fd, 0x10000), 0);
    CHECK_EQ(rl_vm_map_file(&vm, 0x20000, 0x10000, fd, 0), 0);
    CHECK_EQ(rl_vm_map_fd(&vm, 0x40000, 0x10000, fd, 0), 0);
    close(fd);
    changed_parts p = { 0 };
    CHECK(rl_vm_changes_since(&vm, gen, 0, vm.size, &at, note_part, &p));
    CHECK_EQ(p.count, 2);
    CHECK_EQ(p.a[0], 0x20000);
    CHECK_EQ(p.a[1], 0x40000);
    CHECK_EQ(rl_vm_map_fd(&vm, 0x40000, 0x10000, -1, 0), -1);
    CHECK_EQ(vm.map_gen, at);
    rl_vm_destroy(&vm);
}

/**
 * rl_vm_changes_since names the part of each change inside the range asked about; past the ring it cannot tell until
 * region stamps are on, and stamps turned on late tell only of changes after they were made, by 2 MiB region.
 */
TEST(vm_changes_since_names_the_parts_a_change_touched)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x20000, 0x10000, RL_VM_RW, 5, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x800000, 0x10000, RL_VM_RW, 5, RL_VM_FRESH), 0);
    uint64_t gen = vm.map_gen, at = 0;
    CHECK_EQ(rl_vm_set(&vm, 0x24000, 0x4000, RL_VM_R, 5, RL_VM_KEEP), 0);
    changed_parts p = { 0 };
    CHECK(rl_vm_changes_since(&vm, gen, 0x10000, 0x40000, &at, note_part, &p));
    CHECK_EQ(at, vm.map_gen);
    CHECK_EQ(p.count, 1u);
    CHECK_EQ(p.a[0], 0x24000u);
    CHECK_EQ(p.n[0], 0x4000u);
    memset(&p, 0, sizeof p);
    CHECK(rl_vm_changes_since(&vm, gen, 0x26000, 0x10000, &at, note_part, &p));
    CHECK_EQ(p.count, 1u);
    CHECK_EQ(p.a[0], 0x26000u);
    CHECK_EQ(p.n[0], 0x2000u);
    memset(&p, 0, sizeof p);
    CHECK(rl_vm_changes_since(&vm, gen, 0x400000, 0x4000, &at, note_part, &p));
    CHECK_EQ(p.count, 0u);
    /* past the ring with no stamps: it cannot tell */
    gen = vm.map_gen;
    for (uint32_t i = 0; i <= RL_VM_CHANGES; i++)
        CHECK_EQ(rl_vm_set(&vm, 0x800000, 0x4000, (i & 1) ? RL_VM_R : RL_VM_RW, 5, RL_VM_KEEP), 0);
    CHECK(!rl_vm_changes_since(&vm, gen, 0x20000, 0x4000, &at, note_part, &p));
    /* stamps made now tell of no change before them, and of later ones by region */
    rl_vm_region_changes_on(&vm);
    CHECK(!rl_vm_changes_since(&vm, gen, 0x20000, 0x4000, &at, note_part, &p));
    gen = vm.map_gen;
    for (uint32_t i = 0; i <= RL_VM_CHANGES; i++)
        CHECK_EQ(rl_vm_set(&vm, 0x800000, 0x4000, (i & 1) ? RL_VM_R : RL_VM_RW, 5, RL_VM_KEEP), 0);
    memset(&p, 0, sizeof p);
    CHECK(rl_vm_changes_since(&vm, gen, 0x20000, 0x10000, &at, note_part, &p));
    CHECK_EQ(p.count, 0u);
    CHECK(rl_vm_changes_since(&vm, gen, 0x7f0000, 0x20000, &at, note_part, &p));
    CHECK_EQ(p.count, 1u);
    CHECK_EQ(p.a[0], 0x800000u);
    CHECK_EQ(p.n[0], 0x10000u);
    CHECK(!rl_vm_changed_since(&vm, gen, 0x20000, 0x10000));
    rl_vm_destroy(&vm);
}

/** @brief The map a kernel write races in vm_kernel_writes_keep_access_while_the_map_changes. */
typedef struct map_churn {
    rl_vm *vm;
    uint64_t at;
    uint64_t rounds;
    uint64_t done;
} map_churn;

/**
 * @brief Changes the tag of one page back and forth, which splits it from its
 * neighbor and merges it again, and counts each change in `done`.
 */
static void *churn_map(void *arg)
{
    map_churn *m = arg;
    for (uint64_t i = 0; i < m->rounds; i++) {
        rl_vm_set(m->vm, m->at, m->vm->host_page, RL_VM_RW, i & 1 ? 9 : 8, RL_VM_KEEP);
        __atomic_store_n(&m->done, i + 1, __ATOMIC_RELEASE);
    }
    return NULL;
}

/**
 * The writer and the map change take turns: each map change is answered by a
 * batch of kernel writes, and the writer then waits for the next change. The
 * work is fixed by the round count, so the run takes the same number of lock
 * hand-offs however the host schedules the two threads, where a fixed count
 * of writes against an unbounded change loop ran for seconds to minutes
 * depending on how the host's lock is handed over.
 */
TEST(vm_kernel_writes_keep_access_while_the_map_changes)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    uint64_t hp = vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, 2 * hp, 2 * hp, RL_VM_RW, 8, RL_VM_FRESH), 0);
    for (uint64_t k = 0; k < 256; k++)
        CHECK_EQ(rl_vm_set(&vm, (8 + k) * hp, hp, RL_VM_RW, 16 + (k & 1), RL_VM_FRESH), 0);
    uint64_t target = (8 + 255) * hp;
    map_churn m = { &vm, 2 * hp, 20000, 0 };
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, churn_map, &m), 0);
    uint8_t bytes[64];
    memset(bytes, 0x5a, sizeof bytes);
    uint64_t seen = 0;
    while (seen < m.rounds) {
        for (int i = 0; i < 16; i++)
            rl_vm_kernel_write(&vm, target, bytes, sizeof bytes);
        uint64_t now = __atomic_load_n(&m.done, __ATOMIC_ACQUIRE);
        if (now == seen)
            sched_yield();
        seen = now;
    }
    pthread_join(t, NULL);
    CHECK_EQ(rl_vm_host_prot(&vm, target), PROT_READ | PROT_WRITE);
    CHECK(!t_write(target + 5, 1).faulted);
    rl_vm_destroy(&vm);
}

TEST(core_clock_uses_the_guest_rate)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_ns_to_ticks(1000000000ull), 40500000);
    CHECK_EQ(rl_ticks_to_ns(40500000), 1000000000ull);
    CHECK_EQ(rl_ns_to_ticks(1000), 40);
    uint64_t t0 = rl_clock_ns();
    uint64_t a = rl_ns_to_ticks(t0);
    rl_sleep_ns(10000000);
    uint64_t t1 = rl_clock_ns();
    uint64_t d = rl_ns_to_ticks(t1) - a;
    CHECK(d >= 405000);
    CHECK(d <= rl_ns_to_ticks(t1 - t0) + 1);
}

TEST(core_clock_converts_a_fractional_guest_rate_in_both_directions)
{
    rl_guest_desc guest = fake_guest;
    guest.tick_hz = 11;
    guest.tick_hz_denominator = 3;
    CHECK_EQ(rl_core_init(&guest, &fake_cpu), 0);
    CHECK_EQ(rl_ns_to_ticks(2999999999ull), 10u);
    CHECK_EQ(rl_ns_to_ticks(3000000000ull), 11u);
    CHECK_EQ(rl_ticks_to_ns(1), 272727272u);
    CHECK_EQ(rl_ticks_to_ns(11), 3000000000ull);
}

TEST(core_guest_byte_order)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_guest_order16(0x1122), 0x2211);
    CHECK_EQ(rl_guest_order32(0x11223344u), 0x44332211u);
    CHECK_EQ(rl_guest_order64(0x1122334455667788ull), 0x8877665544332211ull);
    rl_cpu_desc le = fake_cpu;
    le.big_endian = false;
    CHECK_EQ(rl_core_init(&fake_guest, &le), 0);
    CHECK_EQ(rl_guest_order32(0x11223344u), 0x11223344u);
}

#if defined(__linux__)
static void guest_name(struct rl_thread *t)
{
    char name[16] = { 0 };
    pthread_getname_np(pthread_self(), name, sizeof name);
    memcpy(t->ctx->r, name, sizeof name);
}

TEST(core_threads_have_numbered_guest_names)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    struct rl_thread *a = rl_thread_alloc(), *b = rl_thread_alloc();
    CHECK(a && b);
    CHECK_EQ(rl_thread_spawn(a, guest_name), 0);
    rl_thread_join(a);
    CHECK_EQ(rl_thread_spawn(b, guest_name), 0);
    rl_thread_join(b);
    CHECK(!strncmp((char *)a->ctx->r, "rl-guest-", 9));
    CHECK(!strncmp((char *)b->ctx->r, "rl-guest-", 9));
    CHECK(strcmp((char *)a->ctx->r, (char *)b->ctx->r));
    rl_thread_free(a);
    rl_thread_free(b);
}
#endif

static void thread_body(struct rl_thread *t)
{
    t->ctx->r[0] = t->ctx->init_mark + 1;
    t->entry = rl_thread_current() == t;
}

TEST(core_threads_carry_the_cpu_context)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    CHECK_EQ((uintptr_t)t->ctx % fake_cpu.ctx_align, 0);
    CHECK_EQ(t->ctx->init_mark, 0x5EED);
    CHECK(t->ctx->k.thread == t);
    CHECK(rl_common(t->ctx) == &t->ctx->k);
    CHECK_EQ(t->ctx->k.pend.sp, RL_SP_NONE);
    CHECK_EQ(t->ctx->tail, 0);
    int binds = g_binds;
    CHECK_EQ(rl_thread_spawn(t, thread_body), 0);
    rl_thread_join(t);
    CHECK_EQ(g_binds, binds + 1);
    CHECK_EQ(t->ctx->r[0], 0x5EEE);
    CHECK_EQ(t->entry, 1);
    rl_thread_bind(t);
    CHECK_EQ(g_binds, binds + 2);
    rl_thread_bind(NULL);
    rl_thread_free(t);
}

static uint64_t fn_a(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[1] = 0xA;
    return RL_OK;
}

static uint64_t fn_b(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[1] = 0xB;
    return RL_OK;
}

static rl_unit unit_of(const rl_fn_entry *e, uint32_t n, uint32_t ctx_size)
{
    rl_unit u;
    memset(&u, 0, sizeof u);
    u.abi_version = RL_ABI_VERSION;
    u.ctx_size = ctx_size;
    u.fn_count = n;
    u.fns = e;
    u.name = "fake";
    return u;
}

TEST(core_dispatch_uses_the_code_granule)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    static const rl_fn_entry odd[] = { { 0x1003, 2, 0, fn_a } };
    rl_unit u = unit_of(odd, 1, sizeof(struct rl_ctx));
    const rl_unit *list[] = { &u };
    CHECK_EQ(rl_units_register(list, 1), -1);
    static const rl_fn_entry two[] = { { 0x1000, 2, 0, fn_a }, { 0x1002, 2, 0, fn_b } };
    u = unit_of(two, 2, 896);
    CHECK_EQ(rl_units_register(list, 1), -1);
    u = unit_of(two, 2, sizeof(struct rl_ctx));
    CHECK_EQ(rl_units_register(list, 1), 0);
    CHECK(rl_dispatch_find(0x1000) == fn_a);
    CHECK(rl_dispatch_find(0x1002) == fn_b);
    CHECK(rl_dispatch_find(0x1001) == NULL);
    CHECK(rl_dispatch_find(0x1004) == NULL);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    CHECK_EQ(t->ctx->k.disp_lo, 0x1000);
    CHECK_EQ(t->ctx->k.disp_count, 2);
    CHECK(t->ctx->k.disp_table[(0x1002 - t->ctx->k.disp_lo) >> 1] == fn_b);
    CHECK_EQ(t->ctx->k.disp_table[1](t->ctx, rl_mem_base()), RL_OK);
    CHECK_EQ(t->ctx->r[1], 0xB);
    static const rl_fn_entry over[] = { { 0x1002, 2, RL_FN_OVERRIDE, fn_a }, { 0x1000, 2, 0, fn_b } };
    u = unit_of(over, 2, sizeof(struct rl_ctx));
    CHECK_EQ(rl_units_register(list, 1), 0);
    CHECK(rl_dispatch_find(0x1002) == fn_a);
    CHECK(rl_dispatch_find(0x1000) == fn_a);
    CHECK(rl_dispatch_find_ctx(t->ctx, 0x1000) == fn_a);
    rl_fn own[2] = {fn_b, NULL};
    rl_dispatch_own(t->ctx, own, 0x2000, 2);
    CHECK(t->ctx->k.disp_table == own);
    CHECK(rl_dispatch_find_ctx(t->ctx, 0x2000) == fn_b);
    CHECK(rl_dispatch_find_ctx(t->ctx, 0x2002) == NULL);
    CHECK(rl_dispatch_find_ctx(t->ctx, 0x2001) == NULL);
    CHECK(rl_dispatch_find_ctx(t->ctx, 0x1000) == NULL);
    CHECK(rl_dispatch_find(0x1000) == fn_a);
    rl_thread_free(t);
}

TEST(core_code_windows_dispatch_code_far_apart_over_a_compact_table)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    /* The x86_64 Mac's layout: the program low, two subcaches 4 GiB apart near 2^47. */
    static const uint64_t ranges[] = {
        0x100001000ull, 0x100002000ull, 0x7ff8123fff00ull, 0x7ff812400100ull, 0x7ffe08000000ull, 0x7ffe08000010ull,
    };
    CHECK_EQ(rl_dispatch_windows(ranges, 2), 0);
    CHECK_EQ(rl_dispatch_windows(ranges, 3), -1);
    CHECK(rl_code_win != NULL);
    rl_units_reset();
    CHECK(rl_code_win == NULL);
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    static const uint64_t high[] = { 0x7ffe08000000ull, 0x800000000001ull };
    CHECK_EQ(rl_dispatch_windows(high, 1), -1);
    CHECK_EQ(rl_dispatch_windows(ranges, 3), 0);
    /* Windows: 0x100000000, 0x7ff812000000 and 0x7ff812400000 (the second range crosses), 0x7ffe08000000. */
    CHECK_EQ(rl_code_index(0x100001234ull), 0x1234);
    CHECK_EQ(rl_code_index(0x7ff8123fff00ull), (1ull << 22) | 0x3fff00);
    CHECK_EQ(rl_code_index(0x7ff812400000ull), 2ull << 22);
    CHECK_EQ(rl_code_index(0x7ffe08000002ull), (3ull << 22) | 2);
    CHECK_EQ(rl_code_index(0x200000000ull), UINT64_MAX);
    CHECK_EQ(rl_code_index(0xffff800000000000ull), UINT64_MAX);
    static const rl_fn_entry e[] = {
        { 0x100001000ull, 2, 0, fn_a },
        { 0x7ff8123ffffeull, 4, RL_FN_RANGE, fn_b },
        { 0x7ffe08000002ull, 2, 0, fn_b },
    };
    rl_unit u = unit_of(e, 3, sizeof(struct rl_ctx));
    const rl_unit *list[] = { &u };
    CHECK_EQ(rl_units_register(list, 1), 0);
    CHECK(rl_dispatch_find(0x100001000ull) == fn_a);
    CHECK(rl_dispatch_find(0x7ff8123ffffeull) == fn_b);
    CHECK(rl_dispatch_find(0x7ff812400000ull) == fn_b);
    CHECK(rl_dispatch_find(0x7ffe08000002ull) == fn_b);
    CHECK(rl_dispatch_find(0x7ffe08000000ull) == NULL);
    CHECK(rl_dispatch_find(0x200001000ull) == NULL);
    CHECK(rl_dispatch_find(0x7ffd08000002ull) == NULL);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    /* Four windows of 4 MiB at a 2-byte granule: 8 Mi slots, not one per granule of the 128 TiB between them. */
    CHECK_EQ(t->ctx->k.disp_lo, 0);
    CHECK_EQ(t->ctx->k.disp_count, 4ull << 21);
    CHECK(t->ctx->k.disp_table[rl_code_index(0x7ffe08000002ull) >> 1] == fn_b);
    CHECK_EQ(rl_dispatch_set(0x7ffe08000000ull, fn_a), 0);
    CHECK(rl_dispatch_find(0x7ffe08000000ull) == fn_a);
    CHECK_EQ(rl_dispatch_set(0x7ffd08000000ull, fn_a), -1);
    CHECK_EQ(rl_dispatch_reserve(0x7ffe08000000ull, 0x7ffe08000100ull), 0);
    CHECK_EQ(rl_dispatch_reserve(0x7ffe08000000ull, 0x7ffe08800000ull), -1);
    static const rl_fn_entry outside[] = { { 0x300000000ull, 2, 0, fn_a } };
    rl_unit o = unit_of(outside, 1, sizeof(struct rl_ctx));
    const rl_unit *olist[] = { &o };
    CHECK_EQ(rl_units_register(olist, 1), -1);
    rl_thread_free(t);
    rl_units_reset();
}

TEST(core_rejects_conflicting_image_ids_in_one_batch)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    static const rl_fn_entry first[] = { { 0x1000, 2, 0, fn_a } };
    static const rl_fn_entry second[] = { { 0x1002, 2, 0, fn_b } };
    rl_unit a = unit_of(first, 1, sizeof(struct rl_ctx));
    rl_unit b = unit_of(second, 1, sizeof(struct rl_ctx));
    memset(a.image_id, 0x11, sizeof a.image_id);
    memset(b.image_id, 0x22, sizeof b.image_id);
    const rl_unit *batch[] = { &a, &b };
    CHECK_EQ(rl_units_register(batch, 2), -1);
    CHECK(rl_dispatch_image() == NULL);
    CHECK(rl_dispatch_find(0x1000) == NULL);
    rl_units_reset();
}

TEST(core_hot_units_accept_sorted_guest_addresses_in_code_windows)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    static const uint64_t ranges[] = { 0x100001000ull, 0x100002000ull };
    CHECK_EQ(rl_dispatch_windows(ranges, 1), 0);
    static const rl_fn_entry base[] = { { 0x100001000ull, 2, 0, fn_a } };
    rl_unit u = unit_of(base, 1, sizeof(struct rl_ctx));
    memset(u.image_id, 0x5a, sizeof u.image_id);
    const rl_unit *list[] = { &u };
    CHECK_EQ(rl_units_register(list, 1), 0);
    static const rl_fn_entry entries[] = { { 0x100001002ull, 2, 0, fn_b }, { 0x100001004ull, 2, 0, fn_b } };
    rl_unit hot = unit_of(entries, 2, sizeof(struct rl_ctx));
    memcpy(hot.image_id, u.image_id, sizeof hot.image_id);
    char why[256];
    CHECK_EQ(rl_unit_add(&hot, why, sizeof why), 0);
    CHECK(rl_dispatch_find(0x100001002ull) == fn_b);
    CHECK(rl_dispatch_find(0x100001004ull) == fn_b);
    rl_units_reset();
}

typedef struct {
    int ready, done, partial;
} startup_reader;

static void *observe_startup(void *arg)
{
    startup_reader *r = arg;
    rl_fn_hit hit;
    do {
        if ((rl_fn_find_guest(0x4000, &hit) && rl_dispatch_find(0x4000) != fn_a) ||
            (rl_dispatch_find(0x4000) && (!rl_dispatch_image() || !rl_fn_find_guest(0x4000, &hit) ||
                                          rl_dispatch_find(0x4002) != fn_b)))
            r->partial = 1;
        __atomic_store_n(&r->ready, 1, __ATOMIC_RELEASE);
        sched_yield();
    } while (!__atomic_load_n(&r->done, __ATOMIC_ACQUIRE));
    return NULL;
}

typedef struct {
    int announced, querying, partial;
} publishing_reader;

static void publish_guest_binding(void *data)
{
    publishing_reader *r = data;
    __atomic_store_n(&r->announced, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&r->querying, __ATOMIC_ACQUIRE))
        sched_yield();
    sched_yield();
}

static void *observe_guest_binding(void *data)
{
    publishing_reader *r = data;
    while (!__atomic_load_n(&r->announced, __ATOMIC_ACQUIRE))
        sched_yield();
    __atomic_store_n(&r->querying, 1, __ATOMIC_RELEASE);
    rl_startup_read_barrier();
    rl_fn_hit hit;
    r->partial = !rl_fn_find_guest(0x4000, &hit) || rl_dispatch_find(0x4000) != fn_a;
    return NULL;
}

TEST(core_startup_guest_binding_and_signal_index_share_publication)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    const rl_fn_entry entry = {0x4000, 2, 0, fn_a};
    const rl_fn_info info = {0x4000, 0x4000, 2, 0, fn_a, "a", "a"};
    const rl_fn_map map = {RL_FN_MAP_VERSION, 1, &info, "a", "a", 0x4000, NULL, NULL};
    const rl_fn_map *maps[] = {&map};
    rl_unit u = unit_of(&entry, 1, sizeof(struct rl_ctx));
    u.maps = maps;
    u.map_count = 1;
    const rl_unit *units[] = {&u};
    publishing_reader r = {0};
    rl_startup *tx = rl_startup_begin();
    CHECK(tx);
    CHECK_EQ(rl_startup_units(tx, units, 1), 0);
    CHECK_EQ(rl_startup_defer(tx, publish_guest_binding, NULL, &r), 0);
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, observe_guest_binding, &r), 0);
    CHECK_EQ(rl_startup_commit(tx), 0);
    pthread_join(t, NULL);
    CHECK(!r.partial);
    rl_units_reset();
}

static void count_action(void *data) { ++*(unsigned *)data; }

TEST(core_startup_failure_disposes_every_stage_and_keeps_prior_registrations)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    const uint8_t previous[RL_IMAGE_ID_BYTES] = {1}, next[RL_IMAGE_ID_BYTES] = {2};
    CHECK_EQ(rl_units_register_flat(0x1000, 0x1004, NULL, 0, previous), 0);
    CHECK_EQ(rl_dispatch_set(0x1000, fn_b), 0);
    unsigned discarded = 0;
    rl_startup *tx = rl_startup_replace();
    CHECK(tx);
    CHECK_EQ(rl_startup_defer(tx, NULL, count_action, &discarded), 0);
    CHECK_EQ(rl_startup_flat(tx, 0x2000, 0x2004, NULL, 0, next), 0);
    CHECK_EQ(rl_startup_set(tx, 0x2000, fn_a), 0);
    CHECK_EQ(rl_startup_flat(tx, 0, 0, NULL, 0, previous), -1);
    CHECK_EQ(rl_startup_commit(tx), -1);
    CHECK_EQ(discarded, 1);
    CHECK(rl_dispatch_image() && rl_dispatch_image()[0] == 1);
    CHECK(!rl_dispatch_find(0x2000) && rl_dispatch_find(0x1000) == fn_b);
    CHECK_EQ(rl_dispatch_set(0x2000, fn_a), -1);
    tx = rl_startup_begin();
    CHECK(tx);
    CHECK_EQ(rl_startup_set(tx, 0x1000, fn_a), 0);
    CHECK_EQ(rl_startup_flat(tx, 0, 0x2000, NULL, 0, NULL), 0);
    CHECK(rl_startup_find(tx, 0x1000) == fn_a && rl_dispatch_find(0x1000) == fn_b);
    CHECK_EQ(rl_startup_commit(tx), 0);
    CHECK(rl_dispatch_find(0x1000) == fn_a);
    rl_units_reset();
}

TEST(core_startup_failed_watch_cannot_be_committed)
{
    rl_units_reset();
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    rl_startup *tx = rl_startup_begin();
    CHECK(tx);
    CHECK_EQ(rl_startup_flat(tx, 0x1000, 0x1002, NULL, 0, NULL), 0);
    CHECK_EQ(rl_startup_set(tx, 0x1000, fn_b), 0);
    rl_startup_watch *watch = rl_startup_watch_begin(tx, &vm, NULL);
    CHECK(watch);
    CHECK_EQ(rl_startup_watch_file(watch, 1, vm.guest_page), -1);
    CHECK_EQ(rl_startup_commit(tx), -1);
    CHECK(!rl_dispatch_find(0x1000));
    rl_vm_destroy(&vm);
}

TEST(core_startup_retry_applies_forced_misses_to_the_committed_view)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(setenv("RELIFT_FORCE_MISS", "3000", 1), 0);
    for (int attempt = 0; attempt < 2; attempt++) {
        rl_startup *tx = rl_startup_begin();
        CHECK(tx);
        CHECK_EQ(rl_startup_flat(tx, 0x3000, 0x3002, NULL, 0, NULL), 0);
        CHECK_EQ(rl_startup_set(tx, 0x3000, fn_a), 0);
        struct rl_thread *t = rl_thread_alloc();
        CHECK(t);
        rl_thread_free(t);
        if (attempt)
            CHECK_EQ(rl_startup_commit(tx), 0);
        else
            rl_startup_abort(tx);
    }
    CHECK(!rl_dispatch_find(0x3000));
    CHECK_EQ(unsetenv("RELIFT_FORCE_MISS"), 0);
    rl_units_reset();
}

TEST(core_startup_excludes_a_hot_writer_even_without_function_maps)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    const uint8_t id[RL_IMAGE_ID_BYTES] = {7};
    CHECK_EQ(rl_units_register_flat(0x1000, 0x1004, NULL, 0, id), 0);
    const rl_fn_entry e = {0x1000, 2, 0, fn_a};
    rl_unit u = unit_of(&e, 1, sizeof(struct rl_ctx));
    memcpy(u.image_id, id, sizeof id);
    char why[128];
    rl_startup *tx = rl_startup_begin();
    CHECK(tx);
    CHECK_EQ(rl_unit_add(&u, why, sizeof why), -1);
    CHECK(!rl_dispatch_find(0x1000));
    rl_startup_abort(tx);
    CHECK_EQ(rl_unit_add(&u, why, sizeof why), 0);
    CHECK(rl_dispatch_find(0x1000) == fn_a);
    rl_units_reset();
}

TEST(core_startup_keeps_reserved_views_for_later_modules)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_dispatch_reserve(0x3000, 0x3010), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t);
    const rl_fn_entry e = {0x3000, 2, 0, fn_b};
    rl_unit u = unit_of(&e, 1, sizeof(struct rl_ctx));
    const rl_unit *units[] = {&u};
    CHECK_EQ(rl_units_register(units, 1), 0);
    struct rl_thread *other = rl_thread_alloc();
    CHECK(other);
    CHECK(rl_common(t->ctx)->disp_table == rl_common(other->ctx)->disp_table);
    CHECK(rl_common(t->ctx)->disp_table[0] == fn_b);
    rl_thread_free(t);
    rl_thread_free(other);
    rl_units_reset();
}

TEST(core_startup_is_private_until_commit)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_dispatch_reserve(0x3000, 0x3002), 0);
    CHECK_EQ(rl_dispatch_set(0x3000, fn_b), 0);
    const rl_fn_entry entry = {0x4000, 2, 0, fn_a};
    rl_fn_info info = {0x4000, 0x4000, 2, 0, fn_a, "a", "a"};
    rl_fn_map map = {RL_FN_MAP_VERSION, 1, &info, "a", "a", 0x4000, NULL, NULL};
    const rl_fn_map *maps[] = {&map};
    rl_unit u = unit_of(&entry, 1, sizeof(struct rl_ctx));
    u.maps = maps;
    u.map_count = 1;
    u.image_id[0] = 42;
    const rl_unit *units[] = {&u};
    rl_fn_hit hit;
    startup_reader r = {0};
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, observe_startup, &r), 0);
    while (!__atomic_load_n(&r.ready, __ATOMIC_ACQUIRE))
        sched_yield();
    for (int attempt = 0; attempt < 2; attempt++) {
        rl_startup *tx = rl_startup_begin();
        CHECK(tx != NULL);
        CHECK_EQ(rl_startup_flat(tx, 0x4000, 0x4010, units, 1, NULL), 0);
        sched_yield();
        CHECK_EQ(rl_startup_set(tx, 0x4002, fn_b), 0);
        CHECK(!rl_dispatch_image());
        CHECK(!rl_dispatch_find(0x4000));
        CHECK(!rl_fn_find_guest(0x4000, &hit));
        CHECK(rl_dispatch_find(0x3000) == fn_b);
        if (!attempt) {
            rl_startup_abort(tx);
            CHECK_EQ(rl_dispatch_set(0x4002, fn_a), -1);
        } else {
            CHECK_EQ(rl_startup_commit(tx), 0);
        }
    }
    __atomic_store_n(&r.done, 1, __ATOMIC_RELEASE);
    pthread_join(t, NULL);
    CHECK(!r.partial);
    CHECK(rl_dispatch_image() && rl_dispatch_image()[0] == 42);
    CHECK(rl_dispatch_find(0x4000) == fn_a);
    CHECK(rl_dispatch_find(0x4002) == fn_b);
    CHECK(rl_fn_find_guest(0x4000, &hit));
    rl_units_reset();
}

#if defined(__linux__) && !defined(__ANDROID__)
TEST(core_startup_does_not_duplicate_a_large_reserved_span_for_one_module)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_dispatch_reserve(0, 32ull << 20), 0);
    CHECK_EQ(rl_dispatch_set(2, fn_a), 0);
    const rl_fn_entry entries[] = {{2, 2, 0, fn_b}, {4, 4, RL_FN_RANGE, fn_b}};
    rl_unit u = unit_of(entries, 2, sizeof(struct rl_ctx));
    const rl_unit *units[] = {&u};
    FILE *statm = fopen("/proc/self/statm", "r");
    CHECK(statm);
    unsigned long pages = 0;
    CHECK_EQ(fscanf(statm, "%lu", &pages), 1);
    fclose(statm);
    struct rlimit saved, limit;
    CHECK_EQ(getrlimit(RLIMIT_AS, &saved), 0);
    limit = saved;
    limit.rlim_cur = (rlim_t)pages * (rlim_t)sysconf(_SC_PAGESIZE) + (8ull << 20);
    CHECK_EQ(setrlimit(RLIMIT_AS, &limit), 0);
    rl_startup *tx = rl_startup_begin();
    int rc = rl_startup_units(tx, units, 1);
    CHECK_EQ(setrlimit(RLIMIT_AS, &saved), 0);
    CHECK_EQ(rc, 0);
    CHECK(rl_startup_find(tx, 2) == fn_a);
    CHECK(rl_startup_find(tx, 6) == fn_b && !rl_dispatch_find(6));
    CHECK_EQ(rl_startup_set(tx, 6, fn_a), 0);
    CHECK(rl_startup_find(tx, 6) == fn_a && !rl_dispatch_find(6));
    CHECK_EQ(rl_startup_commit(tx), 0);
    CHECK(rl_dispatch_find(2) == fn_a && rl_dispatch_find(4) == fn_b && rl_dispatch_find(6) == fn_a);
    rl_units_reset();
}

TEST(core_code_windows_can_retry_after_failed_table_allocation)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    const uint64_t ranges[] = { 0, 16ull << RL_CODE_WIN_SHIFT };
    FILE *statm = fopen("/proc/self/statm", "r");
    CHECK(statm != NULL);
    unsigned long pages = 0;
    CHECK_EQ(fscanf(statm, "%lu", &pages), 1);
    fclose(statm);
    struct rlimit saved, limited;
    CHECK_EQ(getrlimit(RLIMIT_AS, &saved), 0);
    limited = saved;
    limited.rlim_cur = (rlim_t)pages * (rlim_t)sysconf(_SC_PAGESIZE) + (160ull << 20);
    CHECK(limited.rlim_cur <= saved.rlim_max);
    CHECK_EQ(setrlimit(RLIMIT_AS, &limited), 0);
    int rc = rl_dispatch_windows(ranges, 1);
    CHECK_EQ(setrlimit(RLIMIT_AS, &saved), 0);
    CHECK_EQ(rc, -1);
    CHECK(rl_code_win == NULL);
    CHECK_EQ(rl_dispatch_windows(ranges, 1), 0);
    CHECK(rl_code_win != NULL);
    CHECK_EQ(rl_dispatch_set(2, fn_a), 0);
    CHECK(rl_dispatch_find(2) == fn_a);
    rl_units_reset();
}

static void check_failed_registration(bool batch)
{
    enum { ENTRIES = 131072 };
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_dispatch_reserve(0x1000, 0x1000 + 2 * ENTRIES), 0);
    rl_unit base = unit_of(NULL, 0, sizeof(struct rl_ctx));
    memset(base.image_id, 0x5a, sizeof base.image_id);
    const rl_unit *list[] = { &base };
    CHECK_EQ(rl_units_register(list, 1), 0);
    rl_fn_entry *entries = calloc(ENTRIES, sizeof *entries);
    CHECK(entries != NULL);
    for (unsigned i = 0; i < ENTRIES; ++i)
        entries[i] = (rl_fn_entry){ 0x1000 + 2 * i, 2, RL_FN_OVERRIDE, fn_b };
    rl_fn_info info = { 0x1000, 0x1000, 2, 0, fn_b, "failed", "failed" };
    rl_fn_map map = { RL_FN_MAP_VERSION, 1, &info, "failed", "failed", 0x1000, NULL, NULL };
    const rl_fn_map *maps[] = { &map };
    rl_unit hot = unit_of(entries, ENTRIES, sizeof(struct rl_ctx));
    memcpy(hot.image_id, base.image_id, sizeof hot.image_id);
    hot.maps = maps;
    hot.map_count = 1;
    rl_dispatch_set_host_wrap(fn_a);
    FILE *statm = fopen("/proc/self/statm", "r");
    CHECK(statm != NULL);
    unsigned long pages = 0;
    CHECK_EQ(fscanf(statm, "%lu", &pages), 1);
    fclose(statm);
    struct rlimit saved, limited;
    CHECK_EQ(getrlimit(RLIMIT_AS, &saved), 0);
    limited = saved;
    limited.rlim_cur = (rlim_t)pages * (rlim_t)sysconf(_SC_PAGESIZE) + 1024 * 1024;
    CHECK(limited.rlim_cur <= saved.rlim_max);
    CHECK_EQ(setrlimit(RLIMIT_AS, &limited), 0);
    char why[256];
    const rl_unit *units[] = { &hot };
    int rc = batch ? rl_units_register(units, 1) : rl_unit_add(&hot, why, sizeof why);
    CHECK_EQ(setrlimit(RLIMIT_AS, &saved), 0);
    CHECK_EQ(rc, -1);
    if (!batch)
        CHECK(strstr(why, "no memory") != NULL);
    rl_fn_hit hit;
    CHECK(!rl_fn_find_guest(0x1000, &hit));
    CHECK(rl_dispatch_host_fn(0x1000) == NULL);
    free(entries);
    rl_dispatch_set_host_wrap(NULL);
    rl_units_reset();
}

TEST(core_failed_hot_unit_does_not_publish_its_function_map)
{
    check_failed_registration(false);
}

TEST(core_failed_static_batch_does_not_publish_its_function_map)
{
    check_failed_registration(true);
}
#endif

TEST(core_windowed_batch_can_retry_after_a_later_bad_map)
{
    rl_units_reset();
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    const uint64_t pc = 0x100001000ull;
    const uint64_t ranges[] = {pc, pc + 4};
    const rl_fn_entry entries[] = {{pc, 2, 0, fn_a}, {pc + 2, 2, 0, fn_b}};
    rl_fn_info info = {pc, pc, 2, 0, fn_a, "first", "first"};
    rl_fn_map first_map = {RL_FN_MAP_VERSION, 1, &info, "first", "first", pc, NULL, NULL};
    rl_fn_map second_map = {0, 0, NULL, "second", "second", pc + 2, NULL, NULL};
    const rl_fn_map *first_maps[] = {&first_map}, *second_maps[] = {&second_map};
    rl_unit first = unit_of(entries, 1, sizeof(struct rl_ctx));
    rl_unit second = unit_of(entries + 1, 1, sizeof(struct rl_ctx));
    first.maps = first_maps;
    second.maps = second_maps;
    first.map_count = second.map_count = 1;
    first.image_id[0] = second.image_id[0] = 0x5A;
    const rl_unit *units[] = {&first, &second};
    const uint8_t image_id[RL_IMAGE_ID_BYTES] = {0x5A};
    CHECK_EQ(rl_units_register_windows(ranges, 1, units, 2, image_id), -1);
    CHECK(rl_code_win == NULL);
    CHECK(rl_dispatch_image() == NULL);
    CHECK(rl_dispatch_find(pc) == NULL);
    rl_fn_hit hit;
    CHECK(!rl_fn_find_guest(pc, &hit));
    second_map.version = RL_FN_MAP_VERSION;
    CHECK_EQ(rl_units_register_windows(ranges, 1, units, 2, image_id), 0);
    CHECK(rl_code_win != NULL);
    CHECK(rl_dispatch_image() != NULL && rl_dispatch_image()[0] == image_id[0]);
    CHECK(rl_dispatch_find(pc) == fn_a);
    CHECK(rl_dispatch_find(pc + 2) == fn_b);
    CHECK(rl_fn_find_guest(pc, &hit) && hit.map == &first_map);
    rl_units_reset();
}

TEST(core_hot_units_fill_a_fixed_table)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_dispatch_reserve(0x1000, 0x1010), 0);
    static const rl_fn_entry base[] = { { 0x1000, 2, 0, fn_a } };
    rl_unit u = unit_of(base, 1, sizeof(struct rl_ctx));
    memset(u.image_id, 0x5A, sizeof u.image_id);
    const rl_unit *list[] = { &u };
    CHECK_EQ(rl_units_register(list, 1), 0);
    CHECK(rl_dispatch_image() != NULL);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_fn *table = t->ctx->k.disp_table;
    CHECK_EQ(t->ctx->k.disp_count, 8);
    char why[256];
    static const rl_fn_entry hot[] = { { 0x1000, 2, 0, fn_b }, { 0x100a, 2, 0, fn_b } };
    rl_unit h = unit_of(hot, 2, sizeof(struct rl_ctx));
    CHECK_EQ(rl_unit_add(&h, why, sizeof why), -1);
    CHECK(strstr(why, "different image set") != NULL);
    memcpy(h.image_id, u.image_id, sizeof h.image_id);
    h.ctx_size = 896;
    CHECK_EQ(rl_unit_add(&h, why, sizeof why), -1);
    CHECK(strstr(why, "ABI version") != NULL);
    static const rl_fn_entry outside[] = { { 0x1010, 2, 0, fn_b } };
    rl_unit o = h;
    o.ctx_size = sizeof(struct rl_ctx);
    o.fns = outside;
    o.fn_count = 1;
    CHECK_EQ(rl_unit_add(&o, why, sizeof why), -1);
    CHECK(strstr(why, "outside the code range") != NULL);
    h.ctx_size = sizeof(struct rl_ctx);
    CHECK_EQ(rl_unit_add(&h, why, sizeof why), 0);
    CHECK(rl_dispatch_find(0x1000) == fn_a);
    CHECK(rl_dispatch_find(0x100a) == fn_b);
    CHECK(t->ctx->k.disp_table == table);
    CHECK(table[5] == fn_b);
    rl_thread_free(t);
}

/**
 * A guest that declares write marks refuses static and hot units whose code is not marked as setting them (lifted
 * code emitted without marks, or before units said so) and takes marked lifted code and the runtime's own host units;
 * a guest without marks takes all three.
 */
TEST(core_a_guest_with_write_marks_refuses_units_without_them)
{
    rl_guest_desc marked = fake_guest;
    marked.write_marks = true;
    static const rl_fn_entry e[] = { { 0x1000, 2, 0, fn_a } }, hot[] = { { 0x1008, 2, 0, fn_b } };
    rl_unit u = unit_of(e, 1, sizeof(struct rl_ctx));
    memset(u.image_id, 0x5A, sizeof u.image_id);
    const rl_unit *list[] = { &u };
    char why[256];
    for (int marks = 0; marks < 2; marks++) {
        rl_units_reset();
        CHECK_EQ(rl_core_init(marks ? &marked : &fake_guest, &fake_cpu), 0);
        CHECK_EQ(rl_dispatch_reserve(0x1000, 0x1010), 0);
        u.flags = 0;
        CHECK_EQ(rl_units_register(list, 1), marks ? -1 : 0);
        u.flags = RL_UNIT_HOST;
        CHECK_EQ(rl_units_register(list, 1), 0);
        u.flags = RL_UNIT_WRITE_MARKS;
        CHECK_EQ(rl_units_register(list, 1), 0);
        rl_unit h = unit_of(hot, 1, sizeof(struct rl_ctx));
        memcpy(h.image_id, u.image_id, sizeof h.image_id);
        CHECK_EQ(rl_unit_add(&h, why, sizeof why), marks ? -1 : 0);
        if (marks)
            CHECK(strstr(why, "rebuild") != NULL);
        h.flags = RL_UNIT_WRITE_MARKS;
        CHECK_EQ(rl_unit_add(&h, why, sizeof why), 0);
        CHECK(rl_dispatch_find(0x1008) == fn_b);
    }
}

static uint64_t fn_first(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r[1] = 0xF;
    return RL_OK;
}

TEST(core_code_maps_fill_every_slot_of_their_pages)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_dispatch_reserve(0x1000, 0x1000 + 2 * RL_CODE_PAGE_SLOTS), 0);
    static const rl_fn_entry hot[] = { { 0x1000, 2, 0, fn_a } };
    static const rl_fn_entry cold[] = { { 0x1000, 0, 0, fn_b }, { 0x1002, 4, RL_FN_FRAGMENT | RL_FN_RANGE, fn_b } };
    rl_unit h = unit_of(hot, 1, sizeof(struct rl_ctx));
    rl_unit cu = unit_of(cold, 2, sizeof(struct rl_ctx));
    const rl_unit *list[] = { &h, &cu };
    CHECK_EQ(rl_units_register(list, 2), 0);
    CHECK(rl_dispatch_find(0x1004) == fn_b);
    CHECK(rl_dispatch_find(0x1006) == NULL);
    static uint8_t pat[RL_CODE_PAGE_BYTES];
    pat[0] = RL_CODE_HOT | RL_CODE_COLD << 2 | RL_CODE_COLD << 4 | RL_CODE_COLD << 6;
    static const uint32_t pages[] = { 0 };
    rl_code_map m = { RL_CODE_MAP_VERSION, 1, 1, 0x1000, pages, pat, &h, &cu, "fake" };
    const rl_code_map *maps[] = { &m };
    CHECK_EQ(rl_code_maps_register(maps, 1, NULL), -1);
    pat[0] = RL_CODE_HOT | RL_CODE_HOT << 2;
    CHECK_EQ(rl_code_maps_register(maps, 1, NULL), -1);
    pat[0] = RL_CODE_COLD | RL_CODE_COLD << 2 | RL_CODE_COLD << 4;
    CHECK_EQ(rl_code_maps_register(maps, 1, NULL), -1);
    pat[0] = RL_CODE_HOT | RL_CODE_COLD << 2;
    CHECK_EQ(rl_code_maps_register(maps, 1, NULL), -1);
    m.pattern_count = 0;
    pat[0] = RL_CODE_HOT | RL_CODE_COLD << 2 | RL_CODE_COLD << 4;
    CHECK_EQ(rl_code_maps_register(maps, 1, NULL), -1);
    m.pattern_count = 1;
    CHECK_EQ(rl_code_maps_register(maps, 1, fn_first), 0);
    CHECK(rl_dispatch_find(0x1000) == fn_a);
    CHECK(rl_dispatch_find(0x1002) == fn_first);
    CHECK(rl_dispatch_find(0x1004) == fn_first);
    CHECK(rl_dispatch_find(0x1006) == NULL);
    CHECK(rl_dispatch_find(0x1000 + 2 * (RL_CODE_PAGE_SLOTS - 1)) == NULL);
    CHECK_EQ(rl_code_class(0x1006, NULL), RL_CODE_TRAP);
    CHECK_EQ(rl_code_class(0x1002, NULL), RL_CODE_COLD);
    CHECK_EQ(rl_code_class(0x1000 + 2 * RL_CODE_PAGE_SLOTS, NULL), -1);
    CHECK(rl_core_cold(0x1006) == NULL);
    CHECK(rl_core_cold(0x1002) == fn_b);
    CHECK(rl_dispatch_find(0x1002) == fn_b);
    CHECK(rl_core_cold(0x1002) == fn_b);
    CHECK(rl_dispatch_find(0x1004) == fn_first);
}

TEST(core_pad_entries_are_a_table_of_their_own)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    static const rl_fn_entry hot[] = { { 0x1000, 8, 0, fn_a }, { 0x1004, 0, RL_FN_FRAGMENT, fn_first } };
    static const rl_fn_entry cold[] = { { 0x1002, 6, RL_FN_FRAGMENT | RL_FN_RANGE, fn_b } };
    static const rl_fn_entry pads[] = { { 0x1004, 0, RL_FN_FRAGMENT, fn_b } };
    rl_unit h = unit_of(hot, 2, sizeof(struct rl_ctx));
    rl_unit cu = unit_of(cold, 1, sizeof(struct rl_ctx));
    cu.pad_count = 1;
    cu.pads = pads;
    const rl_unit *list[] = { &h, &cu };
    CHECK_EQ(rl_units_register(list, 2), 0);
    CHECK(rl_dispatch_find(0x1004) == fn_first);
    CHECK(rl_dispatch_pad_entry(0x1004) == fn_b);
    CHECK(rl_dispatch_pad_entry(0x1002) == NULL);
    CHECK(rl_dispatch_pad_entry(0x1006) == NULL);
    static const rl_fn_entry later[] = { { 0x1004, 0, RL_FN_FRAGMENT, fn_a }, { 0x1006, 0, RL_FN_FRAGMENT, fn_first } };
    rl_unit l = unit_of(NULL, 0, sizeof(struct rl_ctx));
    l.pad_count = 2;
    l.pads = later;
    const rl_unit *more[] = { &l };
    CHECK_EQ(rl_units_register(more, 1), 0);
    CHECK(rl_dispatch_pad_entry(0x1004) == fn_a);
    CHECK(rl_dispatch_pad_entry(0x1006) == fn_first);
    static const rl_fn_entry unsorted[] = { { 0x1008, 0, 0, fn_a }, { 0x1008, 0, 0, fn_b } };
    l.pads = unsorted;
    CHECK_EQ(rl_units_register(more, 1), -1);
    static const rl_fn_entry odd[] = { { 0x1009, 0, 0, fn_a } };
    l.pad_count = 1;
    l.pads = odd;
    CHECK_EQ(rl_units_register(more, 1), -1);
    l.pads = NULL;
    CHECK_EQ(rl_units_register(more, 1), -1);
    CHECK(rl_dispatch_pad_entry(0x1004) == fn_a);
    rl_units_reset();
    CHECK(rl_dispatch_pad_entry(0x1004) == NULL);
}

TEST(core_dev_miss_without_a_server_says_why)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_miss_info m = { 0x4444, RL_SITE_NONE, RL_MISS_CALL, 0 };
    rl_fn f = rl_core_miss_load(t->ctx, &m, 0);
    capture_end(fds, saved, out, sizeof out);
    CHECK(f == NULL);
#if defined(RL_HOTLOAD)
    CHECK(strstr(out, "hotload") != NULL);
#else
    CHECK_EQ(out[0], 0);
#endif
    rl_thread_free(t);
}

#if defined(__linux__) && !defined(__ANDROID__)
#include "prefetch.h"

static int program_bias(struct dl_phdr_info *info, size_t size, void *out)
{
    (void)size;
    *(uintptr_t *)out = info->dlpi_addr;
    return 1;
}

TEST(core_crash_reports_the_executable_build_id_and_load_bias)
{
    static const char expected[] = "0123456789abcdef1029384756abcdefabcdef01";
    uintptr_t base = UINTPTR_MAX, want = UINTPTR_MAX;
    char id[sizeof expected] = "unused";
    CHECK_EQ(dl_iterate_phdr(program_bias, &want), 1);
    CHECK(!rl_crash_os_program_id(id, sizeof id - 1, &base));
    CHECK(strcmp(id, "unused") == 0);
    CHECK_EQ(base, UINTPTR_MAX);
    CHECK(rl_crash_os_program_id(id, sizeof id, &base));
    CHECK(strcmp(id, expected) == 0);
    CHECK_EQ(base, want);
}

typedef struct prefetch_fixture {
    uintptr_t code;
    uint64_t size, footprint;
    bool shared;
} prefetch_fixture;

static int prefetch_fixture_segment(struct dl_phdr_info *info, size_t size, void *opaque)
{
    (void)size;
    prefetch_fixture *f = opaque;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        uintptr_t start = info->dlpi_addr + p->p_vaddr;
        if (p->p_type == PT_LOAD && (p->p_flags & PF_X) && f->code >= start && f->code - start < p->p_filesz) {
            f->size = p->p_filesz;
            f->footprint = p->p_memsz;
            f->shared = *info->dlpi_name != '\0';
            return 1;
        }
    }
    return 0;
}

TEST(core_prefetch_uses_the_right_image_and_respects_headroom)
{
    void *lib_fn = dlsym(RTLD_DEFAULT, "fgetc");
    CHECK(lib_fn != NULL);
    const uintptr_t code[] = { (uintptr_t)&core_prefetch_uses_the_right_image_and_respects_headroom,
                               (uintptr_t)lib_fn };
    bool stop = false;
    for (unsigned i = 0; i < 2; ++i) {
        prefetch_fixture f = { .code = code[i] };
        CHECK_EQ(dl_iterate_phdr(prefetch_fixture_segment, &f), 1);
        CHECK_EQ(f.shared, i != 0);
        CHECK(f.size > 0);
        CHECK_EQ(rl_prefetch_image(f.code, 4 * f.footprint - 1, &stop), 0);
        CHECK_EQ(rl_prefetch_image(f.code, 4 * f.footprint, &stop), f.size);
    }
    CHECK_EQ(rl_prefetch_image((uintptr_t)&stop, UINT64_MAX, &stop), 0);
    stop = true;
    CHECK_EQ(rl_prefetch_image(code[0], UINT64_MAX, &stop), 0);
}
#endif

TEST(core_pending_and_fatal_reports)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    CHECK_EQ(rl_pend_exit_thread(c), RL_PENDING);
    CHECK_EQ(c->k.pend.kind, RL_PEND_EXIT_THREAD);
    c->r[15] = 0x1234;
    int fds[2];
    static char out[32768];
    char dir[512];
    report_dir(dir, sizeof dir);
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    int a = rl_guest_fatal(c, "test", "bad thing %d", 7);
    int b = rl_core_miss(c, rl_mem_base(), 0x4444, 0);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(a, RL_PENDING);
    CHECK_EQ(b, RL_PENDING);
    CHECK_EQ(c->k.pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(c->k.pend.code, RL_EXIT_SOFTWARE);
    CHECK_EQ(c->k.pend.sp, RL_SP_NONE);
    CHECK_EQ(count_of(out, "kind: test\nsummary: bad thing 7\n"), 1);
    CHECK_EQ(count_of(out, "kind: missed code\nsummary: no function at guest 0x4444\n"), 1);
    CHECK_EQ(count_of(out, "transfer: entry\ntarget: 0x4444\n"), 1);
    CHECK_EQ(count_of(out, "  r15 0x1234\n"), 2);
    CHECK_EQ(count_of(out, "end of report\n"), 2);
    report_dir_done(dir);
    rl_report_reset();
    rl_thread_free(t);
}

TEST(core_unknown_calls_are_reported_once)
{
    int fds[2];
    char out[2048];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    bool s1 = rl_report_unknown(1, "os", "unknown call %d", 1);
    rl_report_unknown(1, "os", "unknown call %d", 1);
    rl_report_unknown(2, "os", "unknown call %d", 2);
    rl_cfg()->strict = true;
    bool s2 = rl_report_unknown(1, "os", "unknown call %d", 1);
    capture_end(fds, saved, out, sizeof out);
    CHECK(!s1);
    CHECK(s2);
    CHECK_EQ(count_of(out, "unknown call 1"), 1);
    CHECK_EQ(count_of(out, "unknown call 2"), 1);
    CHECK_EQ(count_of(out, "[relift warn os]"), 2);
}

TEST(core_config_names_no_guest)
{
    setenv("RELIFT_STRICT", "1", 1);
    setenv("RELIFT_TRACE_OS", "1", 1);
    setenv("RELIFT_ADDRESS_BITS", "36", 1);
    rl_config_load();
    CHECK(rl_cfg()->strict);
    CHECK(rl_cfg()->trace_os);
    CHECK_EQ(rl_cfg()->address_bits, 36);
    unsetenv("RELIFT_STRICT");
    unsetenv("RELIFT_TRACE_OS");
    unsetenv("RELIFT_ADDRESS_BITS");
    rl_config_load();
    CHECK(!rl_cfg()->strict);
    CHECK(!rl_cfg()->trace_os);
    CHECK_EQ(rl_cfg()->address_bits, 0);
}

static uint8_t g_peek_bytes[16] = { 0x1f, 0x20, 0x03, 0xd5, 0xc0, 0x03, 0x5f, 0xd6 };

static bool fake_peek(uint64_t a, void *out, size_t n)
{
    if (a < 0x1800 || a + n > 0x1800 + sizeof g_peek_bytes)
        return false;
    memcpy(out, g_peek_bytes + (a - 0x1800), n);
    return true;
}

static void fake_where(uint64_t a, char *buf, size_t n) { snprintf(buf, n, "fake segment at 0x%llx", (unsigned long long)a); }

static const rl_report_guest fake_report_guest = { fake_peek, fake_where, 4, NULL };

static const rl_fn_info report_fns[] = {
    { 0x1000, 0x1000, 0x20, 0, fn_a, "_ZN5guest4fake1aEv", "guest::fake::a()" },
};
static const rl_fn_map report_map = { RL_FN_MAP_VERSION, 1, report_fns, "fake", "shard0000", 0x1000, NULL, NULL };

/** @brief Reads the whole file at path into buf (NUL terminated); returns its length or -1. */
static long read_all(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    size_t k = fread(buf, 1, n - 1, f);
    fclose(f);
    buf[k] = 0;
    return (long)k;
}

TEST(core_stop_report_names_the_jump_site_and_the_target)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    rl_fn_maps_reset();
    const rl_fn_map *maps[] = { &report_map };
    CHECK_EQ(rl_fn_maps_register(maps, 1), 0);
    rl_report_reset();
    rl_report_info("relift", "0.0.0-test");
    rl_report_module("fake", 0x1000, 0x1000, "00112233");
    rl_report_set_guest(&fake_report_guest);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    c->r[15] = 0x1234;
    char dir[512], path[1400];
    report_dir(dir, sizeof dir);
    CHECK(dir[0] != 0);
    rl_miss_info m = { 0x1800, 0x1008, RL_MISS_JUMP, 0 };
    int fds[2];
    static char out[65536], file[65536];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
#ifndef _WIN32
    mode_t previous_umask = umask(0);
#endif
    int report_rc = rl_report_stop(c, "missed code", "no function at guest 0x1800", &m, path, sizeof path);
#ifndef _WIN32
    umask(previous_umask);
#endif
    CHECK_EQ(report_rc, 0);
    capture_end(fds, saved, out, sizeof out);
    CHECK(strncmp(path, dir, strlen(dir)) == 0);
    CHECK(read_all(path, file, sizeof file) > 0);
    CHECK(strstr(out, file) != NULL);
    CHECK(strstr(out, "[relift error stop] missed code: no function at guest 0x1800; report written to ") != NULL);
    CHECK_EQ(strncmp(file, "relift stop report 1\nkind: missed code\nsummary: no function at guest 0x1800\n"
                           "relift: 0.0.0-test\nmodule: fake base 0x1000 size 0x1000 build 00112233\n",
                     strlen("relift stop report 1\nkind: missed code\nsummary: no function at guest 0x1800\n"
                            "relift: 0.0.0-test\nmodule: fake base 0x1000 size 0x1000 build 00112233\n")),
             0);
    CHECK_EQ(count_of(file, "\ntransfer: jump\ntarget: 0x1800 fake+0x800\n"), 1);
    CHECK_EQ(count_of(file, "\ntarget code: not lifted (outside every lifted function)\n"), 1);
    CHECK_EQ(count_of(file, "\ntarget where: fake segment at 0x1800\n"), 1);
    CHECK_EQ(count_of(file, "\ntarget words 0x1800: d503201f d65f03c0 00000000 00000000\n"), 1);
#ifndef _WIN32
    struct stat report_st;
    CHECK_EQ(stat(path, &report_st), 0);
    CHECK_EQ(report_st.st_mode & 0777, 0600);
#endif
    CHECK_EQ(count_of(file, "\nsite: 0x1008 fake+0x8\nsite function: 0x1000 fake+0x0 guest::fake::a() +0x8\n"), 1);
    CHECK_EQ(count_of(file, "\nsite words: unreadable\n"), 1);
    CHECK_EQ(count_of(file, "\nregisters:\n  r15 0x1234\n"), 1);
#if defined(__linux__) && !defined(__ANDROID__)
    CHECK_EQ(count_of(file, "\nhost program: build "), 1);
    const char *build = strstr(file, "\nhost program: build ") + sizeof("\nhost program: build ") - 1;
    size_t id_len = strspn(build, "0123456789abcdef");
    CHECK(id_len >= 16 && id_len % 2 == 0);
    CHECK(strncmp(build + id_len, " base 0x", sizeof(" base 0x") - 1) == 0);
#endif
    CHECK_EQ(count_of(file, "\nhost backtrace:\n  #0 "), 1);
    CHECK_EQ(count_of(file, "\nend of report\n"), 1);
    report_dir_done(dir);
    rl_report_reset();
    rl_fn_maps_reset();
    rl_thread_free(t);
}

TEST(core_stop_code_miss_writes_the_report_with_the_transfer)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    rl_fn_maps_reset();
    const rl_fn_map *maps[] = { &report_map };
    CHECK_EQ(rl_fn_maps_register(maps, 1), 0);
    rl_report_reset();
    rl_report_info("relift", "0.0.0-test");
    rl_report_module("fake", 0x1000, 0x1000, "00112233");
    rl_report_set_guest(&fake_report_guest);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    char dir[512];
    report_dir(dir, sizeof dir);
    CHECK(dir[0] != 0);
    rl_miss_info m = { 0x1800, 0x1008, RL_MISS_JUMP, 0 };
    int fds[2];
    static char out[65536];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    CHECK_EQ(rl_stop_code_miss(c, "missed code", &m, "no function at guest 0x%x", 0x1800), (uint32_t)RL_EXIT_SOFTWARE);
    capture_end(fds, saved, out, sizeof out);
    CHECK(strstr(out, "[relift error stop] missed code: no function at guest 0x1800; report written to ") != NULL);
    CHECK_EQ(count_of(out, "\ntransfer: jump\ntarget: 0x1800 fake+0x800\n"), 1);
    CHECK_EQ(count_of(out, "\nsite: 0x1008 fake+0x8\n"), 1);
    saved = capture_begin(fds);
    CHECK(saved >= 0);
    CHECK_EQ(rl_stop_code(c, "missed code", "plain %d", 1), (uint32_t)RL_EXIT_SOFTWARE);
    capture_end(fds, saved, out, sizeof out);
    CHECK(strstr(out, "[relift error stop] missed code: plain 1; report written to ") != NULL);
    CHECK_EQ(count_of(out, "\ntransfer: "), 0);
    report_dir_done(dir);
    rl_report_reset();
    rl_fn_maps_reset();
    rl_thread_free(t);
}

TEST(core_stop_reports_of_one_second_get_files_of_their_own)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    rl_report_reset();
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    char dir[512], a[1400], b[1400], c2[1400];
    report_dir(dir, sizeof dir);
    int fds[2];
    static char out[32768];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    CHECK_EQ(rl_report_stop(t->ctx, "test", "one", NULL, a, sizeof a), 0);
    CHECK_EQ(rl_report_stop(t->ctx, "test", "two", NULL, b, sizeof b), 0);
    CHECK_EQ(rl_report_stop(t->ctx, "test", "three", NULL, c2, sizeof c2), 0);
    capture_end(fds, saved, out, sizeof out);
    CHECK(strcmp(a, b) != 0);
    CHECK(strcmp(b, c2) != 0);
    CHECK(strcmp(a, c2) != 0);
    static char text[32768];
    CHECK(read_all(a, text, sizeof text) > 0);
    CHECK(strstr(text, "\nsummary: one\n") != NULL);
    CHECK(read_all(b, text, sizeof text) > 0);
    CHECK(strstr(text, "\nsummary: two\n") != NULL);
    report_dir_done(dir);
    rl_report_reset();
    rl_thread_free(t);
}

TEST(core_a_host_fault_report_goes_to_a_file_too)
{
    char dir[512];
    report_dir(dir, sizeof dir);
    CHECK(dir[0] != 0);
    rl_crash_info ci;
    memset(&ci, 0, sizeof ci);
    ci.kind = "SIGSEGV";
    ci.pc = 0x1234;
    int fds[2];
    static char out[32768];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    rl_crash_report(&ci);
    capture_end(fds, saved, out, sizeof out);
    CHECK(strstr(out, "[relift crash] SIGSEGV") != NULL);
    DIR *d = opendir(dir);
    CHECK(d != NULL);
    int files = 0;
    char path[1024] = "";
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL)
        if (!strncmp(e->d_name, "relift-crash-", 13)) {
            files++;
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        }
    if (d)
        closedir(d);
    CHECK_EQ(files, 1);
    static char text[32768];
    CHECK(read_all(path, text, sizeof text) > 0);
    CHECK(strstr(text, "[relift crash] SIGSEGV") != NULL);
    report_dir_done(dir);
    rl_crash_set_file(NULL);
}

TEST(core_stop_report_takes_a_call_site_from_the_cpu)
{
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    rl_fn_maps_reset();
    const rl_fn_map *maps[] = { &report_map };
    CHECK_EQ(rl_fn_maps_register(maps, 1), 0);
    rl_report_reset();
    rl_report_module("fake", 0x1000, 0x1000, NULL);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_ctx *c = t->ctx;
    c->r[14] = 0x100c;
    rl_miss_info e = rl_core_miss_classify(c, 0x1800, 0);
    CHECK_EQ(e.reason, RL_MISS_ENTRY);
    CHECK_EQ(e.site, RL_SITE_NONE);
    rl_miss_info m = rl_core_miss_classify(c, 0x1800, (uintptr_t)fn_a + 1);
    CHECK_EQ(m.reason, RL_MISS_CALL);
    CHECK_EQ(m.site, 0x100a);
    char dir[512];
    report_dir(dir, sizeof dir);
    int fds[2];
    static char out[65536];
    int saved = capture_begin(fds);
    CHECK(saved >= 0);
    CHECK_EQ(rl_core_miss_at(c, rl_mem_base(), &m), RL_PENDING);
    capture_end(fds, saved, out, sizeof out);
    CHECK_EQ(count_of(out, "\ntransfer: call\ntarget: 0x1800 fake+0x800\n"), 1);
    CHECK_EQ(count_of(out, "\nsite: 0x100a fake+0xa\nsite function: 0x1000 fake+0x0 guest::fake::a() +0xa\n"), 1);
    CHECK_EQ(count_of(out, "\ncaller function: 0x1000 fake+0x0 guest::fake::a() (host _ZN5guest4fake1aEv+0x1)\n"), 1);
    CHECK_EQ(count_of(out, "module: fake base 0x1000 size 0x1000 build -\n"), 1);
    CHECK_EQ(c->k.pend.kind, RL_PEND_EXIT_PROCESS);
    report_dir_done(dir);
    rl_report_reset();
    rl_fn_maps_reset();
    rl_thread_free(t);
}

static void *fake_assets(const char *name, size_t *len)
{
    if (strcmp(name, "packaged/in-an-apk.bin") != 0)
        return NULL;
    *len = 3;
    return memcpy(malloc(3), "apk", 3);
}

TEST(core_finds_shipped_files_by_the_executable_not_the_working_directory)
{
    T_WRITABLE_EXE_DIR();
    char exe[1024], dir[1100], file[1200], cwd[1024];
    CHECK(rl_exe_dir(exe, sizeof exe));
    snprintf(dir, sizeof dir, "%s/assets-%d", exe, (int)getpid());
    snprintf(file, sizeof file, "%s/found.bin", dir);
    CHECK_EQ(mkdir(dir, 0755), 0);
    FILE *f = fopen(file, "wb");
    CHECK(f != NULL);
    fwrite("beside", 1, 6, f);
    fclose(f);
    CHECK(getcwd(cwd, sizeof cwd) != NULL);
    CHECK_EQ(chdir("/"), 0);

    char name[64];
    snprintf(name, sizeof name, "assets-%d/found.bin", (int)getpid());
    size_t len = 0;
    char *data = rl_asset_load(name, &len);
    CHECK(data != NULL);
    CHECK_EQ(len, 6);
    CHECK(data && memcmp(data, "beside", 6) == 0);
    free(data);
    CHECK(rl_asset_load("assets-missing/none.bin", &len) == NULL);

    rl_set_asset_loader(fake_assets);
    data = rl_asset_load("packaged/in-an-apk.bin", &len);
    CHECK(data != NULL);
    CHECK_EQ(len, 3);
    CHECK(data && memcmp(data, "apk", 3) == 0);
    free(data);
    rl_set_asset_loader(NULL);
    CHECK(rl_asset_load("packaged/in-an-apk.bin", &len) == NULL);

    CHECK_EQ(chdir(cwd), 0);
    CHECK_EQ(unlink(file), 0);
    CHECK_EQ(rmdir(dir), 0);
}

static unsigned g_at_exit_runs, g_at_exit_hooked;

static void count_at_exit(void) { g_at_exit_runs++; }

static void hook_after_at_exit(uint32_t code)
{
    (void)code;
    g_at_exit_hooked = g_at_exit_runs;
}

TEST(core_the_process_exit_runs_what_layers_added_once_before_it_ends)
{
    CHECK(rl_at_process_exit(count_at_exit));
    rl_set_exit_hook(hook_after_at_exit);
    rl_process_exit(0);
    CHECK_EQ(g_at_exit_runs, 1u);
    CHECK_EQ(g_at_exit_hooked, 1u);
    rl_process_exit(0);
    CHECK_EQ(g_at_exit_runs, 1u);
    rl_set_exit_hook(NULL);
}

/** @brief Two lifted functions on guest page 2 of a boot() space, registered, and the page made FILE code. */
static int cw_boot(rl_vm *vm, uint64_t *page)
{
    if (boot(vm) != 0 || rl_cw_init(vm) != 0)
        return -1;
    uint64_t gp = vm->guest_page;
    *page = 2 * vm->host_page;
    static rl_fn_entry fns[2];
    fns[0] = (rl_fn_entry){ *page, 2, 0, fn_a };
    fns[1] = (rl_fn_entry){ *page + gp - 2, 2, 0, fn_b };
    static rl_unit u;
    u = unit_of(fns, 2, sizeof(struct rl_ctx));
    const rl_unit *list[] = { &u };
    if (rl_units_register(list, 1) != 0)
        return -1;
    if (rl_vm_set(vm, *page, vm->host_page, RL_VM_RX, 0, RL_VM_FRESH) != 0)
        return -1;
    return rl_cw_set(*page, vm->host_page, RL_CW_FILE);
}

static uint64_t arm_page;
static unsigned delta_hooks;

static void arm_during_delta(uint64_t addr, uint64_t size, int content)
{
    (void)addr;
    (void)size;
    (void)content;
    delta_hooks++;
    if (arm_page) {
        uint64_t page = arm_page;
        arm_page = 0;
        rl_cw_watch(page);
    }
}

TEST(vm_delta_preserves_current_neighbors_and_skips_clean_pages)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    uint64_t pg = vm.host_page * 2;
    CHECK_EQ(rl_vm_set(&vm, pg, 2 * vm.host_page, RL_VM_RW, 1, RL_VM_FRESH), 0);
    uint64_t addr = pg + vm.host_page - 8;
    uint8_t before[16] = { 0 }, after[16] = { 1, 0, 3, 4, 0, 6, 7, 8 };
    static const rl_vm_change_hook hook = { arm_during_delta, map_done };
    vm.change_hook = &hook;
    delta_hooks = 0;
    t_mem()[addr + 1] = 91;
    t_mem()[addr + 4] = 92;
    t_mem()[addr + 8] = 93;
    CHECK_EQ(rl_vm_kernel_delta_checked(&vm, addr, before, after, sizeof before), 0);
    CHECK_EQ(delta_hooks, 1);
    CHECK_EQ(t_mem()[addr + 1], 91);
    CHECK_EQ(t_mem()[addr + 4], 92);
    CHECK_EQ(t_mem()[addr + 8], 93);
    CHECK_EQ(t_mem()[addr + 7], 8);
    CHECK_EQ(rl_vm_kernel_delta_checked(&vm, addr, before, before, sizeof before), 0);
    CHECK_EQ(delta_hooks, 1);
    CHECK_EQ(rl_vm_kernel_delta_checked(&vm, addr + 4, before, after, 4), 0);
    CHECK_EQ(t_mem()[addr + 4], 1);
    CHECK_EQ(t_mem()[addr + 5], 6);
    vm.change_hook = NULL;
    rl_vm_destroy(&vm);
}

static unsigned delta_stores;

static void store_delta_bytes(uint8_t *dst, const uint8_t *before, const uint8_t *after, size_t n)
{
    delta_stores++;
    for (size_t i = 0; i < n; i++)
        if (before[i] != after[i])
            dst[i] = after[i];
}

TEST(vm_delta_preflights_a_late_watch_and_read_only_page)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    CHECK_EQ(rl_cw_set(pg, vm.host_page, RL_CW_RUN), 0);
    CHECK_EQ(rl_vm_set(&vm, pg - vm.host_page, 2 * vm.host_page, RL_VM_RW, 1, RL_VM_KEEP), 0);
    static const rl_vm_change_hook hook = { arm_during_delta, map_done };
    vm.change_hook = &hook;
    arm_page = pg;
    uint64_t before[2] = { 0 }, after[2] = { 37, 47 };
    const char *reason = rl_vm_kernel_delta_checked(&vm, pg - 8, before, after, sizeof before);
    CHECK(reason && strcmp(reason, "vm-delta-code-watch") == 0);
    CHECK(rl_cw_query(pg).watched);
    CHECK_EQ(t_mem()[pg - 8], 0);
    CHECK_EQ(t_mem()[pg], 0);
    delta_stores = 0;
    reason = rl_vm_kernel_delta_apply_checked(&vm, pg - 8, before, after, sizeof before, store_delta_bytes);
    CHECK(reason && strcmp(reason, "vm-delta-code-watch") == 0);
    CHECK_EQ(delta_stores, 0);
    vm.change_hook = NULL;
    CHECK_EQ(rl_cw_set(pg, vm.host_page, RL_CW_NONE), 0);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_R, 1, RL_VM_KEEP), 0);
    reason = rl_vm_kernel_delta_checked(&vm, pg - 8, before, after, sizeof before);
    CHECK(reason && strcmp(reason, "vm-delta-not-writable") == 0);
    CHECK_EQ(t_mem()[pg - 8], 0);
    CHECK_EQ(t_mem()[pg], 0);
    delta_stores = 0;
    reason = rl_vm_kernel_delta_apply_checked(&vm, pg - 8, before, after, sizeof before, store_delta_bytes);
    CHECK(reason && strcmp(reason, "vm-delta-not-writable") == 0);
    CHECK_EQ(delta_stores, 0);
    after[1] = 0;
    CHECK(!rl_vm_kernel_delta_apply_checked(&vm, pg - 8, before, after, sizeof before, store_delta_bytes));
    CHECK_EQ(delta_stores, 1);
    CHECK(!memcmp(t_mem() + pg - 8, after, sizeof after));
    rl_vm_destroy(&vm);
}

static uint8_t *delta_rwx_neighbor;
static int delta_rwx_writer_rc;

static void *write_delta_neighbor(void *arg)
{
    __atomic_store_n((uint8_t *)arg, 91, __ATOMIC_RELAXED);
    return NULL;
}

static void run_delta_neighbor(uint64_t addr, uint64_t size, int content)
{
    (void)addr;
    (void)size;
    (void)content;
    pthread_t writer;
    delta_rwx_writer_rc = pthread_create(&writer, NULL, write_delta_neighbor, delta_rwx_neighbor);
    if (!delta_rwx_writer_rc)
        delta_rwx_writer_rc = pthread_join(writer, NULL);
}

TEST(vm_delta_publishes_on_untracked_writable_executable_page)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    CHECK_EQ(rl_cw_init(&vm), 0);
    const uint64_t pg = vm.host_page * 2;
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RW | RL_VM_X, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ | PROT_WRITE);
    CHECK_EQ(rl_cw_query(pg).kind, RL_CW_NONE);
    const uint8_t before[8] = {0}, after[8] = {37, 0, 47, 57};
    const uint8_t expected[8] = {37, 91, 47, 57};
    static const rl_vm_change_hook hook = {run_delta_neighbor, map_done};
    delta_rwx_neighbor = vm.base + pg + 1;
    vm.change_hook = &hook;
    const char *reason = rl_vm_kernel_delta_checked(&vm, pg, before, after, sizeof before);
    vm.change_hook = NULL;
    CHECK_EQ(delta_rwx_writer_rc, 0);
    CHECK(reason == NULL);
    CHECK_EQ(memcmp(vm.base + pg, expected, sizeof expected), 0);
    CHECK_EQ(rl_cw_query(pg).kind, RL_CW_NONE);
    CHECK_EQ(rl_cw_set(pg, vm.guest_page, RL_CW_RUN), 0);
    CHECK(!rl_cw_query(pg).watched);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ | PROT_WRITE);
    const uint8_t next[8] = {37, 91, 47, 58};
    reason = rl_vm_kernel_delta_checked(&vm, pg, expected, next, sizeof next);
    CHECK(reason && strcmp(reason, "vm-delta-code-watch") == 0);
    CHECK_EQ(memcmp(vm.base + pg, expected, sizeof expected), 0);
    CHECK_EQ(rl_cw_watch(pg), 0);
    CHECK(rl_cw_query(pg).watched);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ);
    reason = rl_vm_kernel_delta_checked(&vm, pg, expected, next, sizeof next);
    CHECK(reason && strcmp(reason, "vm-delta-code-watch") == 0);
    CHECK_EQ(memcmp(vm.base + pg, expected, sizeof expected), 0);
    CHECK_EQ(rl_cw_set(pg, vm.guest_page, RL_CW_NONE), 0);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RX, 1, RL_VM_KEEP), 0);
    reason = rl_vm_kernel_delta_checked(&vm, pg, expected, next, sizeof next);
    CHECK(reason && strcmp(reason, "vm-delta-not-writable") == 0);
    CHECK_EQ(memcmp(vm.base + pg, expected, sizeof expected), 0);
    rl_vm_destroy(&vm);
}

TEST(vm_delta_preflights_linked_text)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    const uint64_t pg = vm.host_page * 2;
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RW, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, pg + vm.host_page, vm.host_page, RL_VM_RW, 2, RL_VM_FRESH), 0);
    uint32_t i = 0;
    while (i < vm.count && vm.blocks[i].addr != pg + vm.host_page)
        i++;
    CHECK(i < vm.count);
    vm.linked_only = true;
    vm.blocks[i].linked_exec = 1;
    const uint8_t before[2] = { 0 }, after[2] = { 37, 47 };
    const uint64_t addr = pg + vm.host_page - 1;
    const char *reason = rl_vm_kernel_delta_checked(&vm, addr, before, after, sizeof before);
    CHECK(reason && strcmp(reason, "vm-delta-linked-write") == 0);
    CHECK_EQ(t_mem()[addr], 0);
    CHECK_EQ(t_mem()[addr + 1], 0);
    vm.blocks[i].linked_exec = 0;
    CHECK_EQ(rl_vm_kernel_delta_checked(&vm, addr, before, after, sizeof before), 0);
    CHECK_EQ(t_mem()[addr], 37);
    CHECK_EQ(t_mem()[addr + 1], 47);
    rl_vm_destroy(&vm);
}

TEST(vm_delta_refuses_watched_neighbor_in_same_host_page)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&fake_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init(&vm, 32, 0x4000), 0);
    CHECK_EQ(rl_cw_init(&vm), 0);
    const uint64_t addr = vm.host_page, code = addr + vm.guest_page;
    CHECK(code < addr + vm.host_page);
    CHECK_EQ(rl_vm_set(&vm, addr, vm.host_page, RL_VM_RW, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_cw_set(code, vm.guest_page, RL_CW_RUN), 0);
    CHECK_EQ(rl_cw_watch(code), 0);
    uint64_t before = 0, after = 37;
    const char *reason = rl_vm_kernel_delta_checked(&vm, addr, &before, &after, sizeof before);
    CHECK(reason && strcmp(reason, "vm-delta-code-watch") == 0);
    CHECK_EQ(vm.base[addr], 0);
    CHECK(rl_cw_query(code).watched);
    rl_vm_destroy(&vm);
}

TEST(codewatch_a_write_to_lifted_code_drops_its_dispatch)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    rl_cw_page q = rl_cw_query(pg);
    CHECK_EQ(q.kind, RL_CW_FILE);
    CHECK(q.pristine);
    CHECK(q.watched);
    CHECK(t_write(pg + 4, 1).faulted);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RX | RL_VM_W, 0, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ);
    CHECK(rl_dispatch_find(pg) == fn_a);
    CHECK(!t_write(pg + 4, 0x77).faulted);
    CHECK_EQ(t_mem()[pg + 4], 0x77);
    q = rl_cw_query(pg);
    CHECK(!q.pristine);
    CHECK(!q.watched);
    CHECK_EQ(q.gen, 1);
    CHECK(rl_dispatch_find(pg) == NULL);
    CHECK(rl_dispatch_find(pg + vm.guest_page - 2) == NULL);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ | PROT_WRITE);
    CHECK_EQ(rl_cw_stats_get().faults, 1);
    CHECK(!t_write(pg + 5, 0x78).faulted);
    CHECK_EQ(rl_cw_stats_get().faults, 1);
    CHECK_EQ(rl_cw_set(pg, vm.host_page, RL_CW_FILE), 0);
    CHECK(rl_dispatch_find(pg) == fn_a);
    CHECK(rl_cw_query(pg).pristine);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ);
    rl_vm_destroy(&vm);
}

TEST(codewatch_a_file_mapping_keeps_only_its_own_dispatch_slots)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    /* A table of 16 pages of code: a keep of the whole table would read 16 times a page's slots. */
    CHECK_EQ(rl_dispatch_reserve(pg, pg + 16 * vm.host_page), 0);
    uint64_t page_slots = vm.host_page >> rl_core_cpu()->code_shift;
    uint64_t before = rl_dispatch_keep_scanned();
    CHECK_EQ(rl_cw_set(pg, vm.host_page, RL_CW_FILE), 0);
    CHECK_EQ(rl_dispatch_keep_scanned() - before, page_slots);
    /* A slot filled after the keep survives a write and a re-mapping. */
    CHECK_EQ(rl_dispatch_set(pg + 8, fn_b), 0);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RX | RL_VM_W, 0, RL_VM_KEEP), 0);
    CHECK(!t_write(pg + 4, 0x77).faulted);
    CHECK(rl_dispatch_find(pg + 8) == NULL);
    CHECK_EQ(rl_cw_set(pg, vm.host_page, RL_CW_FILE), 0);
    CHECK(rl_dispatch_find(pg + 8) == fn_b);
    CHECK(rl_dispatch_find(pg) == fn_a);
    rl_vm_destroy(&vm);
}

TEST(codewatch_run_pages_fault_only_while_watched)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    uint64_t run = 6 * vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, run, vm.host_page, RL_VM_RW | RL_VM_X, 0, RL_VM_FRESH), 0);
    CHECK_EQ(rl_cw_set(run, vm.host_page, RL_CW_RUN), 0);
    CHECK_EQ(rl_cw_query(run + vm.host_page).kind, RL_CW_NONE);
    CHECK(!rl_cw_query(run).watched);
    CHECK(!t_write(run, 1).faulted);
    CHECK_EQ(rl_cw_watch(run), 0);
    CHECK(rl_cw_query(run).watched);
    CHECK_EQ(rl_vm_host_prot(&vm, run), PROT_READ);
    uint32_t g = rl_cw_query(run).gen;
    uint64_t faults = rl_cw_stats_get().faults;
    CHECK(!t_write(run + 9, 2).faulted);
    CHECK_EQ(rl_cw_query(run).gen, g + 1);
    CHECK(!rl_cw_query(run).watched);
    CHECK_EQ(rl_vm_host_prot(&vm, run), PROT_READ | PROT_WRITE);
    CHECK(!t_write(run + 9, 3).faulted);
    CHECK_EQ(rl_cw_stats_get().faults, faults + 1);
    CHECK_EQ(rl_cw_query(run).gen, g + 1);
    CHECK(rl_dispatch_find(pg) == fn_a);
    for (uint32_t i = 0; i < RL_CW_CHECKED_FAULTS; i++) {
        CHECK_EQ(rl_cw_watch(run), 0);
        CHECK(!t_write(run + 9, (uint8_t)i).faulted);
    }
    CHECK(rl_cw_checked(run));
    CHECK_EQ(rl_cw_watch(run), 0);
    CHECK(!rl_cw_query(run).watched);
    CHECK_EQ(rl_cw_watch(4 * vm.host_page), -1);
    CHECK_EQ(rl_cw_set(run, vm.host_page, RL_CW_NONE), 0);
    CHECK_EQ(rl_cw_query(run).kind, RL_CW_NONE);
    CHECK(!rl_cw_checked(run));
    rl_vm_destroy(&vm);
}

TEST(codewatch_a_read_only_code_page_still_faults_for_the_guest)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    t_probe p = t_write(pg + 2, 1);
    CHECK(p.faulted);
    CHECK_EQ(p.addr, pg + 2);
    CHECK(rl_cw_query(pg).pristine);
    CHECK_EQ(rl_cw_stats_get().faults, 0);
    rl_vm_destroy(&vm);
}

TEST(codewatch_kernel_write_on_a_watched_writable_page)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RW, 0, RL_VM_KEEP), 0);
    CHECK(rl_cw_query(pg).watched);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ);
    const uint8_t b = 37;
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, pg + 8, &b, 1), 0);
    CHECK_EQ(t_mem()[pg + 8], b);
    CHECK(!rl_cw_query(pg).watched);
    CHECK(rl_dispatch_find(pg) == NULL);
    CHECK(!t_write(pg + 9, 47).faulted);
    CHECK_EQ(rl_cw_watch(pg), 0);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ);
    rl_vm_kernel_copy(&vm, pg + 10, pg + 8, 2);
    CHECK_EQ(t_mem()[pg + 10], b);
    CHECK_EQ(t_mem()[pg + 11], 47);
    CHECK(!rl_cw_query(pg).watched);
    CHECK(!t_write(pg + 12, 57).faulted);
    rl_vm_destroy(&vm);
}

typedef struct cw_kernel_race {
    uint64_t page;
    int ready;
    int start;
    int result;
} cw_kernel_race;

static void *cw_kernel_watch(void *arg)
{
    cw_kernel_race *r = arg;
    r->result = rl_cw_watch(r->page);
    __atomic_store_n(&r->ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&r->start, __ATOMIC_ACQUIRE)) {}
    for (unsigned i = 0; i < 512 && r->result == 0; i++)
        r->result = rl_cw_watch(r->page);
    return NULL;
}

TEST(codewatch_watch_races_checked_kernel_writes)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RW, 0, RL_VM_KEEP), 0);
    CHECK(rl_cw_query(pg).watched);
    if (vm.host_page > vm.guest_page) {
        const uint8_t byte = 37;
        CHECK_EQ(rl_vm_kernel_write_checked(&vm, pg, &byte, 1), 0);
        CHECK(!rl_cw_query(pg).watched);
        CHECK(rl_cw_query(pg + vm.guest_page).watched);
        CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ);
        CHECK_EQ(rl_cw_set(pg + vm.guest_page, vm.host_page - vm.guest_page, RL_CW_NONE), 0);
        CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ | PROT_WRITE);
        CHECK_EQ(rl_cw_watch(pg), 0);
    }
    cw_kernel_race race = { .page = pg };
    pthread_t watcher;
    CHECK_EQ(pthread_create(&watcher, NULL, cw_kernel_watch, &race), 0);
    while (!__atomic_load_n(&race.ready, __ATOMIC_ACQUIRE)) {}
    const uint8_t first = 1;
    int write_rc = rl_vm_kernel_write_checked(&vm, pg + 32, &first, 1);
    __atomic_store_n(&race.start, 1, __ATOMIC_RELEASE);
    for (unsigned i = 1; i < 512 && write_rc == 0; i++) {
        uint8_t byte = (uint8_t)(1 + i % 251);
        write_rc = rl_vm_kernel_write_checked(&vm, pg + 32 + i, &byte, 1);
    }
    CHECK_EQ(pthread_join(watcher, NULL), 0);
    CHECK_EQ(race.result, 0);
    CHECK_EQ(write_rc, 0);
    for (unsigned i = 0; i < 512; i++)
        CHECK_EQ(t_mem()[pg + 32 + i], 1 + i % 251);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), rl_cw_query(pg).watched ? PROT_READ : PROT_READ | PROT_WRITE);
    rl_vm_destroy(&vm);
}

TEST(codewatch_kernel_writes_and_remaps_end_the_code)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    uint8_t b[4] = { 1, 2, 3, 4 };
    rl_vm_kernel_write(&vm, pg + 8, b, sizeof b);
    CHECK_EQ(t_mem()[pg + 11], 4);
    CHECK(!rl_cw_query(pg).pristine);
    CHECK(rl_dispatch_find(pg) == NULL);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ);
    CHECK_EQ(rl_cw_set(pg, vm.host_page, RL_CW_FILE), 0);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    CHECK(!rl_cw_query(pg).pristine);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RW, 0, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ | PROT_WRITE);
    CHECK_EQ(t_mem()[pg + 11], 0);
    CHECK_EQ(rl_cw_set(pg, vm.host_page, RL_CW_FILE), 0);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RW | RL_VM_X, 0, RL_VM_KEEP), 0);
    /* A write into a host page ends the code of all its guest pages (the fault path does the same for the whole host page). */
    rl_cw_will_write(pg, vm.host_page);
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ | PROT_WRITE);
    CHECK(rl_dispatch_find(pg) == NULL);
    rl_vm_destroy(&vm);
}

/** @brief A thread that watches a code page over and over while the test writes it. */
typedef struct cw_race {
    uint64_t page;
    uint64_t rounds;
    int stop;
} cw_race;

static void *cw_rewatch(void *arg)
{
    cw_race *r = arg;
    while (!__atomic_load_n(&r->stop, __ATOMIC_ACQUIRE)) {
        rl_cw_watch(r->page);
        __atomic_add_fetch(&r->rounds, 1, __ATOMIC_RELEASE);
    }
    return NULL;
}

/**
 * The fault hook's unwatch and another thread's watch race; once both stop, the host page has write access exactly
 * when the page is not watched, so no later write can land on watched code unseen.
 */
TEST(codewatch_watch_races_writes_and_ends_consistent)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    uint64_t run = 6 * vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, run, vm.host_page, RL_VM_RW | RL_VM_X, 0, RL_VM_FRESH), 0);
    uint64_t rounds = 0;
    for (int k = 0; k < 40; k++) {
        CHECK_EQ(rl_cw_set(run, vm.host_page, RL_CW_RUN), 0);
        cw_race r = { run, 0, 0 };
        pthread_t t;
        CHECK_EQ(pthread_create(&t, NULL, cw_rewatch, &r), 0);
        /* At least 400 writes, and until the other thread has run once (it may not be scheduled for a while on a loaded
         * machine); bounded, so a thread that never runs still ends the loop. */
        for (int i = 0; i < 400 || (i < 100000000 && __atomic_load_n(&r.rounds, __ATOMIC_ACQUIRE) == 0); i++)
            CHECK(!t_write(run + 1, (uint8_t)i).faulted);
        __atomic_store_n(&r.stop, 1, __ATOMIC_RELEASE);
        pthread_join(t, NULL);
        rounds += r.rounds;
        bool watched = rl_cw_query(run).watched;
        CHECK_EQ(rl_vm_host_prot(&vm, run), watched ? PROT_READ : PROT_READ | PROT_WRITE);
        uint32_t g = rl_cw_query(run).gen;
        CHECK(!t_write(run + 2, 1).faulted);
        CHECK(!watched || rl_cw_query(run).gen == g + 1);
    }
    CHECK(rounds > 0);
    rl_vm_destroy(&vm);
}

static bool g_same;
static bool cw_same(uint64_t addr, uint64_t size)
{
    (void)addr;
    (void)size;
    return g_same;
}

TEST(codewatch_lifted_bytes_written_back_get_their_code_back)
{
    rl_vm vm;
    uint64_t pg;
    CHECK_EQ(cw_boot(&vm, &pg), 0);
    rl_cw_set_verify(cw_same);
    CHECK_EQ(rl_vm_set(&vm, pg, vm.host_page, RL_VM_RX | RL_VM_W, 0, RL_VM_KEEP), 0);
    CHECK(!t_write(pg + 4, 0x77).faulted);
    CHECK(rl_dispatch_find(pg) == NULL);
    CHECK(!rl_code_pristine(pg, pg + 8));
    g_same = false;
    CHECK_EQ(rl_cw_try_restore(pg), 0);
    CHECK(rl_cw_query(pg).watched);
    CHECK_EQ(rl_cw_try_restore(pg), 0);
    g_same = true;
    CHECK_EQ(rl_cw_try_restore(pg), 0);
    CHECK(!t_write(pg + 4, 0x00).faulted);
    CHECK_EQ(rl_cw_try_restore(pg), 1);
    CHECK(rl_cw_query(pg).pristine);
    CHECK(rl_dispatch_find(pg) == fn_a);
    CHECK(rl_code_pristine(pg, pg + 8));
    CHECK_EQ(rl_vm_host_prot(&vm, pg), PROT_READ);
    rl_cw_set_verify(NULL);
    rl_vm_destroy(&vm);
}

static const rl_guest_desc slot_guest = {
    .name = "slots",
    .page_size = 0x1000,
    .address_bits = 47,
    .tick_hz = 1000000,
};

/** @brief A host read through the address table, as lifted code makes it; whether it faulted and where. */
static t_probe tbl_read(uint64_t a, bool *guard, uint8_t *v)
{
    t_probe p = { false, 0 };
    rl_fault_catch fc;
    rl_fault_catch *prev = rl_fault_arm(&fc);
    if (RL_FAULT_SETJMP(fc.jb) == 0) {
        *v = *(volatile uint8_t *)RL_TBL_HOST(a);
    } else {
        p.faulted = true;
        p.addr = fc.fault.guest_addr;
        *guard = fc.fault.guard_slot;
    }
    rl_fault_disarm(prev);
    return p;
}

/**
 * A space with an address table (the x86_64 Mac guest's layout: slot 0 and slot 0x7ff): guest addresses go through
 * every rl_vm call and the table to the same bytes, a fault in a used slot names its exact guest address, a fault in
 * a slot nothing is mapped in is flagged as known only modulo the slot size, and the high half reaches the guard too.
 */
TEST(an_address_table_space_maps_two_far_slots_and_faults_exactly_in_them)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&slot_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init_size(&vm, 3ull << RL_SLOT_SHIFT, 0), 0);
    const uint16_t used[2] = { 0, 0x7ff };
    CHECK_EQ(rl_vm_slots_init(&vm, used, 2), 0);
    rl_fault_install(&vm);
    const uint64_t cache = 0x7ff800000000ull, page = 0x7fffffe00000ull, low = 0x100000000ull;
    CHECK(rl_vm_contains(&vm, cache, 0x1000));
    CHECK(rl_vm_contains(&vm, low, 0x1000));
    CHECK(!rl_vm_contains(&vm, 0x100000000000ull, 1));
    CHECK(!rl_vm_contains(&vm, 0x7fffffffff00ull, 0x200));
    CHECK(!rl_vm_contains(&vm, 0xffff800000000000ull, 1));
    CHECK_EQ(rl_vm_set(&vm, cache, 0x4000, RL_VM_RW, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, page, 0x1000, RL_VM_R, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, low, 0x1000, RL_VM_RW, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_set(&vm, 0x100000000000ull, 0x1000, RL_VM_RW, 1, RL_VM_FRESH), -1);
    rl_vm_kernel_write(&vm, cache + 0x10, "cache", 6);
    rl_vm_kernel_write(&vm, page + 0x20, "page", 5);
    rl_vm_kernel_write(&vm, low, "low", 4);
    char b[8] = { 0 };
    rl_vm_kernel_read(&vm, b, page + 0x20, 5);
    CHECK(strcmp(b, "page") == 0);
    CHECK(strcmp((const char *)RL_TBL_HOST(cache + 0x10), "cache") == 0);
    CHECK(strcmp((const char *)rl_vm_host(&vm, low), "low") == 0);
    CHECK(RL_TBL_HOST(low) == rl_vm_host(&vm, low));
    rl_vm_block q = rl_vm_query(&vm, page + 0x20);
    CHECK_EQ(q.addr, page);
    CHECK_EQ(q.perm, RL_VM_R);
    bool guard = false;
    uint8_t v;
    t_probe p = tbl_read(cache + 0x5000, &guard, &v);
    CHECK(p.faulted);
    CHECK_EQ(p.addr, cache + 0x5000);
    CHECK(!guard);
    p = tbl_read(0x5a0000001234ull, &guard, &v);
    CHECK(p.faulted);
    CHECK(guard);
    CHECK_EQ(p.addr, 0x5a0000001234ull & ((1ull << RL_SLOT_SHIFT) - 1));
    guard = false;
    p = tbl_read(0xffff800000000040ull, &guard, &v);
    CHECK(p.faulted);
    CHECK(guard);
    rl_vm_destroy(&vm);
}

TEST(an_address_table_refuses_a_space_with_write_marks_and_bad_sizes)
{
    rl_vm vm;
    CHECK_EQ(rl_core_init(&slot_guest, &fake_cpu), 0);
    CHECK_EQ(rl_vm_init_size(&vm, 3ull << RL_SLOT_SHIFT, 0), 0);
    const uint16_t used[2] = { 0, 0x7ff }, twice[2] = { 5, 5 };
    CHECK_EQ(rl_vm_slots_init(&vm, used, 1), -1);
    CHECK_EQ(rl_vm_slots_init(&vm, twice, 2), -1);
    CHECK_EQ(rl_vm_slots_init(&vm, used, 2), 0);
    CHECK_EQ(rl_cw_init(&vm), -1);
    rl_vm_destroy(&vm);
}

/** A write stamp moves when an armed page is written, by a store into the space or the runtime's own copy, and only then. */
TEST(core_write_stamps_see_every_write_to_an_armed_range)
{
    rl_vm vm;
    CHECK_EQ(boot(&vm), 0);
    uint64_t hp = vm.host_page;
    CHECK_EQ(rl_vm_set(&vm, 8 * hp, 4 * hp, RL_VM_RW, 0, RL_VM_FRESH), 0);
    rl_wstamp *w = rl_wstamp_new(&vm, 8 * hp, 4 * hp);
    CHECK(w != NULL);
    CHECK(rl_wstamp_new(&vm, 8 * hp + 1, hp) == NULL); /* unaligned */
    uint64_t s0 = rl_wstamp_arm(w, 9 * hp + 16, 2 * hp - 16);
    CHECK_EQ(s0, 0);
    /* Reads change nothing. */
    CHECK(!t_read(9 * hp + 20).faulted);
    CHECK_EQ(rl_wstamp_arm(w, 9 * hp + 16, 2 * hp - 16), s0);
    /* A store into the range retries after the hook and moves the stamp; the byte is written. */
    CHECK(!t_write(10 * hp + 3, 0x5A).faulted);
    CHECK_EQ(vm.base[10 * hp + 3], 0x5A);
    uint64_t s1 = rl_wstamp_arm(w, 9 * hp + 16, 2 * hp - 16);
    CHECK(s1 > s0);
    CHECK_EQ(rl_wstamp_arm(w, 9 * hp + 16, 2 * hp - 16), s1);
    /* A store outside the range (still in the tracker) leaves the range's stamp alone. */
    CHECK_EQ(rl_wstamp_arm(w, 11 * hp, hp), 0);
    CHECK(!t_write(11 * hp + 1, 1).faulted);
    CHECK_EQ(rl_wstamp_arm(w, 9 * hp + 16, 2 * hp - 16), s1);
    /* The runtime's own copy into an armed page (a DMA, an EFB copy) faults into the hook too. */
    memset(vm.base + 9 * hp + 100, 7, 8);
    uint64_t s2 = rl_wstamp_arm(w, 9 * hp + 16, 2 * hp - 16);
    CHECK(s2 > s1);
    /* A write the tracker is told of. */
    rl_wstamp_wrote(w, 10 * hp, 1);
    CHECK(rl_wstamp_arm(w, 9 * hp + 16, 2 * hp - 16) > s2);
    rl_wstamp_free(w);
    CHECK(!t_write(9 * hp, 1).faulted);
    rl_vm_destroy(&vm);
}
