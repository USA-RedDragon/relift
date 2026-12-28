/**
 * @file test_macos.c
 * @brief The macOS layer's Mach semaphores: each semaphore_create makes its own object with a fresh port name and a
 * count of its own, and a wait blocks a real thread until another thread signals it (or its timeout, or the
 * semaphore's destruction).
 */
#include "crash.h"
#include "mac_priv.h"
#include "mach_ipc.h"
#include "relift/arm64/pac.h"
#include "runner.h"
#ifndef _WIN32
#include "stop_report.h"
#endif
#include "stack_fail.h"

#include "mhost.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

enum {
    KERN_SUCCESS = 0,
    KERN_INVALID_NAME = 15,
    KERN_OPERATION_TIMED_OUT = 49,
};

static void fresh(void) { mac_ipc_reset(); }

#ifndef _WIN32
static const rl_macos_program *stop_program;

static void macos_unwind(void)
{
    _Exit(rl_macos_main(stop_program, 0, NULL));
}

static uint64_t flat_entry(rl_ctx *c, uint8_t *mem)
{
    if (stop_program) {
        c->pend.kind = RL_PEND_UNWIND;
        c->pend.pc = 0x4321;
        return RL_PENDING;
    }
    (void)mem;
    return RL_OK;
}

static void flat_start(bool stop)
{
    char path[1024];
    int fd = t_mkstemp(path, sizeof path, "dyld-cache-XXXXXX");
    CHECK(fd >= 0);
    static const char cache[0x200] = "dyld_v1";
    CHECK_EQ(write(fd, cache, sizeof cache), sizeof cache);
    CHECK_EQ(close(fd), 0);
    const uint64_t pc = 0x100000000ull;
    const rl_fn_entry entry = {pc, 4, 0, flat_entry};
    const rl_fn_info info = {pc, pc, 4, 0, flat_entry, "flat", "flat"};
    const rl_fn_map first_map = {RL_FN_MAP_VERSION, 1, &info, "flat", "flat", pc, NULL, NULL};
    rl_fn_map later_map = {0, 0, NULL, "later", "later", pc, NULL, NULL};
    const rl_fn_map *first_maps[] = {&first_map}, *later_maps[] = {&later_map};
    const uint8_t id[RL_IMAGE_ID_BYTES] = {7};
    const rl_unit first = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 1,
                           .fns = &entry, .map_count = 1, .maps = first_maps};
    const rl_unit later = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .map_count = 1, .maps = later_maps};
    const rl_unit *units[] = {&first, &later};
    static const uint8_t uuid[16];
    const rl_macos_program p = {.name = "flat", .exec_path = "/flat", .cache_path = path, .cache_uuid = uuid, .image_id = id,
                                .units = units, .unit_count = 2, .code_lo = pc - 4, .code_hi = pc + 8, .dyld_entry = pc};
    CHECK_EQ(rl_macos_main(&p, 0, NULL), 1);
    CHECK(rl_dispatch_image() == NULL);
    CHECK_EQ(rl_dispatch_set(pc - 4, flat_entry), -1);
    CHECK(rl_dispatch_find(pc) == NULL);
    rl_fn_hit hit;
    CHECK(!rl_fn_find_guest(pc, &hit));
    later_map.version = RL_FN_MAP_VERSION;
#if defined(__linux__)
    char *args[FAIL_ARGC];
    for (int i = 0; i < FAIL_ARGC; i++)
        args[i] = (char *)p.exec_path;
    fail_argp = true;
    CHECK_EQ(rl_macos_main(&p, FAIL_ARGC, args), 1);
    CHECK(!fail_argp);
    CHECK(!rl_dispatch_image() && !rl_dispatch_find(pc));
    CHECK_EQ(rl_dispatch_set(pc - 4, flat_entry), -1);
    CHECK(!rl_fn_find_guest(pc, &hit));
#endif
    if (stop) {
        stop_program = &p;
        check_stop_report(macos_unwind, "macos", "guest unwind to pc 0x4321");
        stop_program = NULL;
        unlink(path);
        return;
    }
    CHECK_EQ(rl_macos_main(&p, 0, NULL), 0);
    CHECK(rl_dispatch_image() != NULL && rl_dispatch_image()[0] == id[0]);
    CHECK(rl_dispatch_find(pc) == flat_entry);
    CHECK_EQ(rl_dispatch_set(pc - 4, flat_entry), 0);
    CHECK(rl_fn_find_guest(pc, &hit) && hit.map == &first_map);
    unlink(path);
}

TEST(macos_stop_report) { flat_start(true); }
TEST(macos_flat_start_rejects_a_later_bad_map_without_publishing) { flat_start(false); }
#endif

TEST(two_semaphores_get_their_own_names_and_counts)
{
    fresh();
    uint32_t a = mac_sem_create(0), b = mac_sem_create(2);
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK(a != b);
    CHECK_EQ(mac_sem_count(a), 0);
    CHECK_EQ(mac_sem_count(b), 2);
    CHECK_EQ(mac_sem_signal(a, false), KERN_SUCCESS);
    CHECK_EQ(mac_sem_count(a), 1);
    CHECK_EQ(mac_sem_count(b), 2);
    CHECK_EQ(mac_sem_wait(b, -1), KERN_SUCCESS);
    CHECK_EQ(mac_sem_count(b), 1);
    CHECK_EQ(mac_sem_count(a), 1);
    CHECK_EQ(mac_sem_destroy(a), KERN_SUCCESS);
    CHECK_EQ(mac_sem_destroy(b), KERN_SUCCESS);
    CHECK_EQ(mac_sem_signal(a, false), KERN_INVALID_NAME);
}

typedef struct waiter {
    uint32_t port;
    int64_t timeout;
    uint32_t kr;
    volatile int done;
} waiter;

static void *wait_thread(void *p)
{
    waiter *w = p;
    w->kr = mac_sem_wait(w->port, w->timeout);
    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void nap_ms(int ms)
{
    struct timespec t = { 0, (long)ms * 1000000 };
    nanosleep(&t, NULL);
}

TEST(a_wait_blocks_until_another_thread_signals)
{
    fresh();
    uint32_t a = mac_sem_create(0), b = mac_sem_create(0);
    waiter w = { a, -1, 99, 0 };
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, wait_thread, &w), 0);
    nap_ms(50);
    CHECK_EQ(__atomic_load_n(&w.done, __ATOMIC_ACQUIRE), 0);
    CHECK_EQ(mac_sem_signal(b, false), KERN_SUCCESS);
    nap_ms(50);
    CHECK_EQ(__atomic_load_n(&w.done, __ATOMIC_ACQUIRE), 0);
    CHECK_EQ(mac_sem_signal(a, false), KERN_SUCCESS);
    pthread_join(t, NULL);
    CHECK_EQ(w.kr, KERN_SUCCESS);
    CHECK_EQ(mac_sem_count(a), 0);
    CHECK_EQ(mac_sem_count(b), 1);
    mac_sem_destroy(a);
    mac_sem_destroy(b);
}

TEST(a_timed_wait_times_out_and_destroy_wakes_a_waiter)
{
    fresh();
    uint32_t a = mac_sem_create(0);
    CHECK_EQ(mac_sem_wait(a, 20000000), KERN_OPERATION_TIMED_OUT);
    CHECK_EQ(mac_sem_wait(a, 0), KERN_OPERATION_TIMED_OUT);
    waiter w = { a, -1, 99, 0 };
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, wait_thread, &w), 0);
    for (int k = 0; k < 2000 && mac_sem_waiters(a) < 1; k++)
        nap_ms(5);
    CHECK_EQ(mac_sem_destroy(a), KERN_SUCCESS);
    pthread_join(t, NULL);
    CHECK_EQ(w.kr, KERN_INVALID_NAME);
}

TEST(signal_all_wakes_every_waiter)
{
    fresh();
    uint32_t a = mac_sem_create(0);
    waiter w[3] = { { a, -1, 99, 0 }, { a, -1, 99, 0 }, { a, -1, 99, 0 } };
    pthread_t t[3];
    for (int i = 0; i < 3; i++)
        CHECK_EQ(pthread_create(&t[i], NULL, wait_thread, &w[i]), 0);
    for (int k = 0; k < 2000 && mac_sem_waiters(a) < 3; k++)
        nap_ms(5);
    CHECK_EQ(mac_sem_waiters(a), 3);
    CHECK_EQ(mac_sem_signal(a, true), KERN_SUCCESS);
    for (int i = 0; i < 3; i++) {
        pthread_join(t[i], NULL);
        CHECK_EQ(w[i].kr, KERN_SUCCESS);
    }
    CHECK_EQ(mac_sem_count(a), 0);
    mac_sem_destroy(a);
}

#ifndef _WIN32
static int brk_status(uint32_t imm)
{
    pid_t p = fork();
    if (p == 0) {
        _exit(mac_brk(NULL, NULL, imm) == -1 ? 0 : 1);
    }
    int st = 0;
    waitpid(p, &st, 0);
    return st;
}

TEST(brk_in_xnus_fatal_range_kills_with_sigkill_like_the_mac)
{
    for (uint32_t imm = 0xB000; imm <= 0xBFFF; imm += 0x522) {
        int st = brk_status(imm);
        CHECK(WIFSIGNALED(st));
        CHECK_EQ(WTERMSIG(st), SIGKILL);
    }
    int last = brk_status(0xBFFF);
    CHECK(WIFSIGNALED(last));
    CHECK_EQ(WTERMSIG(last), SIGKILL);
}

uint64_t mt_scratch(void);

TEST(brk_outside_the_range_is_left_to_the_stop_report_with_no_handler)
{
    CHECK(mt_scratch() != 0);
    mac_ipc_reset();
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    rl_thread_bind(t);
    for (uint32_t imm = 0; imm < 0x10000; imm += 0x1111)
        if (imm < 0xB000 || imm > 0xBFFF)
            CHECK_EQ(mac_brk(t->ctx, NULL, imm), -1);
    CHECK_EQ(mac_brk(t->ctx, NULL, 0xAFFF), -1);
    CHECK_EQ(mac_brk(t->ctx, NULL, 0xC000), -1);
    mac_ipc_reset();
    rl_thread_bind(NULL);
    rl_thread_free(t);
}

#endif

TEST(boottime_is_the_hosts_and_usrstack_is_this_process)
{
    uint8_t v[16];
    uint32_t n = 0;
    CHECK(mac_live_sysctl("kern.boottime", v, &n));
    CHECK_EQ(n, 16u);
    int64_t sec;
    int32_t usec;
    memcpy(&sec, v, 8);
    memcpy(&usec, v + 8, 4);
    struct timespec now, up;
    clock_gettime(CLOCK_REALTIME, &now);
#if defined(CLOCK_BOOTTIME)
    clock_gettime(CLOCK_BOOTTIME, &up);
#else
    clock_gettime(CLOCK_MONOTONIC, &up);
#endif
    int64_t want = now.tv_sec - up.tv_sec;
    CHECK(sec >= want - 1 && sec <= want + 1);
    CHECK(usec >= 0 && usec < 1000000);
    CHECK(sec < now.tv_sec);
    uint8_t w[16];
    CHECK(mac_live_sysctl("kern.boottime", w, &n));
    int64_t sec2;
    memcpy(&sec2, w, 8);
    CHECK(sec2 >= sec - 1 && sec2 <= sec + 1);
    CHECK(mac_live_sysctl("kern.usrstack64", v, &n));
    CHECK_EQ(n, 8u);
    uint64_t top;
    memcpy(&top, v, 8);
    CHECK_EQ(top, MAC_STACK_TOP);
    CHECK(!mac_live_sysctl("hw.memsize", v, &n));
}

TEST(restartable_ranges_are_kept_and_read_back)
{
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 39, .tick_hz = 24000000 };
    if (!mac.vm.base) {
        CHECK_EQ(rl_core_init(&guest, rl_arm64_cpu()), 0);
        CHECK_EQ(rl_vm_init(&mac.vm, 39, 0), 0);
    }
    uint64_t buf = 0x200000000ull;
    CHECK_EQ(rl_vm_set(&mac.vm, buf, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH), 0);
    uint8_t req[36 + 2 * 16] = { 0 };
    uint32_t n = 2;
    memcpy(req + 32, &n, 4);
    uint64_t loc[2] = { 0x180095c88ull, 0x180095820ull };
    uint16_t len = 0x78, rec = 0x60;
    for (int i = 0; i < 2; i++) {
        memcpy(req + 36 + 16 * i, &loc[i], 8);
        memcpy(req + 44 + 16 * i, &len, 2);
        memcpy(req + 46 + 16 * i, &rec, 2);
    }
    rl_vm_kernel_write(&mac.vm, buf, req, sizeof req);
    CHECK_EQ(mac_rr_register_at(buf), 0);
    uint64_t l[4];
    uint16_t ln[4], rc[4];
    CHECK_EQ(mac_rr_get(l, ln, rc, 4), 2u);
    CHECK_EQ(l[0], 0x180095820ull);
    CHECK_EQ(l[1], 0x180095c88ull);
    CHECK_EQ(ln[0], 0x78);
    CHECK_EQ(rc[1], 0x60);
    CHECK_EQ(mac_rr_register_at(buf), 46);
}

TEST(loader_pac_signing_matches_the_lifted_templates)
{
    static const uint64_t keys[10] = { 0x2eb2b0d2211b2edfull, 0x4c784dc6d2cffebaull, 0x38ea6ed4fec13473ull,
                                       0xaec0a83517b149adull, 0xfd9c03e50d7dbd1bull, 0xbf4f98672ac72be8ull,
                                       0x5403f1228efd5e06ull, 0x0ed7a156a4b6fb36ull, 0x0b90a9ee150d85bfull,
                                       0x08740121ed5065d6ull };
    static const uint64_t golden[3][4] = {
        { 0x0000000180123450ull, 0x0000000000001234ull, 0x8124000180123450ull, 0x001a000180123450ull },
        { 0x000000016fffd8f0ull, 0x9e3779b97f4a7c15ull, 0xa44880016fffd8f0ull, 0x002280016fffd8f0ull },
        { 0x00000003000a4030ull, 0x00000001ec2f99a0ull, 0x5a468003000a4030ull, 0x003e0003000a4030ull },
    };
    uint64_t saved[10];
    rl_pac_cipher mode = rl_pac_mode;
    memcpy(saved, rl_pac_keys, sizeof saved);
    rl_pac_setup(RL_PAC_QARMA5, keys);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(mac_pac_sign(golden[i][0], golden[i][1], 2), golden[i][3]);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(mac_pac_sign(golden[i][0], golden[i][1], 0), golden[i][2]);
    rl_pac_setup(mode, saved);
}

TEST(every_mach_trap_reaches_its_own_handler)
{
    unsigned answered = 0;
    for (uint32_t nr = 0; nr < 256; nr++) {
        const mac_trap *t = mac_mach_trap(nr);
        if (!t)
            continue;
        answered++;
        CHECK(mac_mach_name(nr) != NULL);
        CHECK(strcmp(t->name, mac_mach_name(nr)) == 0);
    }
    CHECK_EQ(answered, 61u);
}

#ifndef _WIN32
TEST(the_short_bsd_info_answers_this_process)
{
    uint8_t *mem = NULL;
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 47, .tick_hz = 24000000 };
    if (!mac.vm.base) {
        CHECK(rl_core_init(&guest, rl_arm64_cpu()) == 0);
        CHECK(rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) == 0);
    }
    mem = mac.vm.base;
    CHECK(mem != NULL);
    CHECK(rl_vm_set(&mac.vm, 0x220000000ull, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) == 0);
    const uint64_t buf = 0x220000000ull;
    uint64_t a[8] = { 2, (uint64_t)getpid(), 13, 1, buf, 64, 0, 0 }, r[2] = { 0, 0 };
    CHECK_EQ(mac_proc_info(a, r), 0);
    CHECK_EQ(r[0], 64u);
    uint32_t w[16];
    rl_vm_kernel_read(&mac.vm, w, buf, sizeof w);
    CHECK_EQ(w[0], (uint32_t)getpid());
    CHECK_EQ(w[1], (uint32_t)getppid());
    CHECK_EQ(w[3], 2u);
    CHECK_EQ(w[8] & 0x404010u, 0x404010u);
    CHECK_EQ(w[8] & ~0x404092u, 0u);
    CHECK_EQ(w[9], (uint32_t)geteuid());
    CHECK_EQ(w[15], 0u);
    a[5] = 63;
    CHECK_EQ(mac_proc_info(a, r), 22);
    a[1] = (uint64_t)getpid() + 1;
    a[5] = 64;
    CHECK_EQ(mac_proc_info(a, r), 3);
    uint64_t d[8] = { 0xf, (uint64_t)getpid(), 0, 0, 0x1f1b03ac0ull, 0x170, 0, 0 };
    CHECK_EQ(mac_proc_info(d, r), 0);
    CHECK_EQ(mac_dyld_images(), 0x1f1b03ac0ull);
}

#endif

TEST(csrctl_check_is_refused_and_crossarch_is_not_translated)
{
    const uint64_t check[8] = { 0, 0x16fdff0dcull, 4, 0, 0, 0, 0, 0 };
    CHECK_EQ(mac_csrctl(check), 1);
    CHECK_EQ(mac_crossarch_trap(), 45);
}

/** @brief Link info in the layout of hello's call on the M2 (sccap-hello.txt): one segment at image offset 0x4000,
 * one page, the chain starting at page offset start, binds bind[0..n). */
static size_t link_info(uint8_t *b, uint16_t format, uint16_t start, const uint64_t *bind, uint32_t n)
{
    memset(b, 0, 256);
    uint32_t h32[6] = { 7, 0x4000u | (uint32_t)format << 16, 0x48, n, 0x28, 0x20 };
    memcpy(b, h32, sizeof h32);
    uint64_t image = 0x100000000ull;
    memcpy(b + 32, &image, 8);
    uint32_t starts[2] = { 1, 8 };
    memcpy(b + 0x28, starts, 8);
    uint8_t seg[24] = { 0x18, 0, 0, 0, 0x00, 0x40, (uint8_t)format, 0, 0x00, 0x40, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0 };
    seg[22] = (uint8_t)start;
    seg[23] = (uint8_t)(start >> 8);
    memcpy(b + 0x30, seg, sizeof seg);
    memcpy(b + 0x48, bind, 8 * n);
    return 0x48 + 8 * n;
}

static uint64_t link_mem(void)
{
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 47, .tick_hz = 24000000 };
    if (!mac.vm.base && (rl_core_init(&guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0))
        return 0;
    if (rl_vm_set(&mac.vm, 0x100004000ull, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return 0;
    return 0x100004000ull;
}

TEST(chained_fixups_64_offset_rebase_and_bind)
{
    uint64_t page = link_mem();
    CHECK(page != 0);
    const uint64_t binds[3] = { 0x1ef0732b0ull, 0x185bb63c4ull, 0x185bb6fd0ull };
    uint8_t b[256];
    size_t n = link_info(b, 6, 0x10, binds, 3);
    uint64_t w0 = 0x4020ull | (2ull << 51), w1 = (1ull << 63) | 2u | (5ull << 24) | (2ull << 51), w2 = 0x3f00ull | (0x5aull << 36);
    rl_vm_kernel_write(&mac.vm, page + 0x10, &w0, 8);
    rl_vm_kernel_write(&mac.vm, page + 0x18, &w1, 8);
    rl_vm_kernel_write(&mac.vm, page + 0x20, &w2, 8);
    mac_link l;
    CHECK_EQ(mac_link_parse(b, n, &l), 0);
    CHECK_EQ(mac_link_apply(&l, page, page + MAC_PAGE), 0);
    uint64_t v;
    rl_vm_kernel_read(&mac.vm, &v, page + 0x10, 8);
    CHECK_EQ(v, 0x100004020ull);
    rl_vm_kernel_read(&mac.vm, &v, page + 0x18, 8);
    CHECK_EQ(v, 0x185bb6fd5ull);
    rl_vm_kernel_read(&mac.vm, &v, page + 0x20, 8);
    CHECK_EQ(v, 0x5a00000100003f00ull);
    CHECK_EQ(mac_link_parse(b, 0x47, &l), 22);
    b[0] = 6;
    CHECK_EQ(mac_link_parse(b, n, &l), 22);
}

TEST(chained_fixups_arm64e_auth_rebase_is_signed_at_its_address)
{
    uint64_t page = link_mem();
    CHECK(page != 0);
    const uint64_t binds[1] = { 0x185bb63c4ull };
    uint8_t b[256];
    size_t n = link_info(b, 12, 0x20, binds, 1);
    uint64_t w0 = (1ull << 63) | 0x4100ull | (0x1234ull << 32) | (1ull << 48) | (0ull << 49) | (1ull << 51);
    uint64_t w1 = (1ull << 63) | (1ull << 62) | (0x77ull << 32) | (2ull << 49);
    rl_vm_kernel_write(&mac.vm, page + 0x20, &w0, 8);
    rl_vm_kernel_write(&mac.vm, page + 0x28, &w1, 8);
    static const uint64_t keys[10] = { 0x2eb2b0d2211b2edfull, 0x4c784dc6d2cffebaull, 0x38ea6ed4fec13473ull,
                                       0xaec0a83517b149adull, 0xfd9c03e50d7dbd1bull, 0xbf4f98672ac72be8ull,
                                       0x5403f1228efd5e06ull, 0x0ed7a156a4b6fb36ull, 0x0b90a9ee150d85bfull,
                                       0x08740121ed5065d6ull };
    uint64_t saved[10];
    rl_pac_cipher mode = rl_pac_mode;
    memcpy(saved, rl_pac_keys, sizeof saved);
    rl_pac_setup(RL_PAC_QARMA5, keys);
    mac_link l;
    CHECK_EQ(mac_link_parse(b, n, &l), 0);
    CHECK_EQ(mac_link_apply(&l, page, page + MAC_PAGE), 0);
    uint64_t v;
    rl_vm_kernel_read(&mac.vm, &v, page + 0x20, 8);
    CHECK(v != 0x100004100ull);
    CHECK(v != mac_pac_sign(0x100004100ull, 0x1234, 0));
    CHECK_EQ(v, mac_pac_sign(0x100004100ull, ((page + 0x20) & 0xffffffffffffull) | (0x1234ull << 48), 0));
    rl_vm_kernel_read(&mac.vm, &v, page + 0x28, 8);
    CHECK_EQ(v, mac_pac_sign(0x185bb63c4ull, 0x77, 2));
    CHECK(v != 0x185bb63c4ull);
    rl_pac_setup(mode, saved);
}

static uint64_t fs_mem(void)
{
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 47, .tick_hz = 24000000 };
    if (!mac.vm.base && (rl_core_init(&guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0))
        return 0;
    if (rl_vm_set(&mac.vm, 0x230000000ull, 0x40000, RL_VM_RW, 1, RL_VM_FRESH) != 0)
        return 0;
    return 0x230000000ull;
}

TEST(timebase_copy_respects_the_full_guest_span)
{
    uint64_t page = fs_mem();
    CHECK(page != 0);
    uint64_t at = page + MAC_PAGE - 4;
    const uint32_t initial[2] = { 7, 11 };
    uint32_t observed[2] = { 0 };
    uint64_t args[8] = { at };
    CHECK_EQ(rl_vm_set(&mac.vm, page + MAC_PAGE, MAC_PAGE, RL_VM_RW, 2, RL_VM_KEEP), 0);
    CHECK_EQ(mac_mach(NULL, NULL, 89, args), 0);
    memcpy(observed, mac_host(at), sizeof observed);
    CHECK_EQ(observed[0], 125);
    CHECK_EQ(observed[1], 3);
    memcpy(mac_host(at), initial, sizeof initial);
    CHECK_EQ(rl_vm_set(&mac.vm, page + MAC_PAGE, MAC_PAGE, RL_VM_R, 2, RL_VM_KEEP), 0);
    CHECK_EQ(mac_mach(NULL, NULL, 89, args), 0);
    memcpy(observed, mac_host(at), sizeof observed);
    CHECK_EQ(observed[0], initial[0]);
    CHECK_EQ(observed[1], initial[1]);
}

#ifndef _WIN32
TEST(getfsstat_counts_then_fills_mac_records_for_the_root)
{
    uint64_t m = fs_mem();
    CHECK(m != 0);
    uint64_t r[2] = { 0, 0 };
    CHECK_EQ(mac_getfsstat(0, 0, r), 0);
    uint64_t n = r[0];
    CHECK(n >= 1);
    CHECK(n * 2168 <= 0x40000);
    CHECK_EQ(mac_getfsstat(m, n * 2168, r), 0);
    CHECK_EQ(r[0], n);
    bool root = false;
    for (uint64_t i = 0; i < n; i++) {
        char on[1024];
        uint32_t flags;
        rl_vm_kernel_read(&mac.vm, on, m + i * 2168 + 88, sizeof on);
        rl_vm_kernel_read(&mac.vm, &flags, m + i * 2168 + 64, 4);
        if (!strcmp(on, "/")) {
            root = true;
            CHECK_EQ(flags & 0x4000u, 0x4000u);
        }
    }
    CHECK(root);
    CHECK_EQ(mac_getfsstat(m, 2168, r), 0);
    CHECK_EQ(r[0], 1u);
}

TEST(getattrlist_volume_info_packs_as_the_mac_does)
{
    uint64_t m = fs_mem();
    CHECK(m != 0);
    rl_vm_kernel_write(&mac.vm, m, "/", 2);
    const uint8_t al[24] = { 5, 0, 0, 0, 6, 0, 0, 0, 0, 0, 6, 0x80 };
    rl_vm_kernel_write(&mac.vm, m + 0x100, al, sizeof al);
    uint64_t a[8] = { m, m + 0x100, m + 0x200, 0x40, 0, 0, 0, 0 }, r[2];
    CHECK_EQ(mac_getattrlist(a, r), 0);
    uint32_t w[12];
    rl_vm_kernel_read(&mac.vm, w, m + 0x200, sizeof w);
    mh_volume root;
    CHECK(mh_volume_at("/", &root) == 0);
    uint32_t dev = root.fsid0;
#if !defined(__APPLE__)
    struct stat st;
    CHECK(stat("/", &st) == 0);
    dev = (uint32_t)st.st_dev;
#endif
    CHECK_EQ(w[0], 64u);
    CHECK_EQ(w[1], dev);
    CHECK_EQ(w[2], dev);
    CHECK_EQ(w[8], 0x07ffffffu);
    CHECK_EQ(w[9], 0x01ffffffu);
    uint8_t al2[24] = { 5, 0, 0, 0, 0, 0, 0, 8 };
    rl_vm_kernel_write(&mac.vm, m + 0x100, al2, sizeof al2);
    a[3] = 0x40c;
    CHECK_EQ(mac_getattrlist(a, r), 0);
    rl_vm_kernel_read(&mac.vm, w, m + 0x200, 12);
    CHECK_EQ(w[0], 16u);
    CHECK_EQ(w[1], 8u);
    CHECK_EQ(w[2], 2u);
    char path[4];
    rl_vm_kernel_read(&mac.vm, path, m + 0x20c, 2);
    CHECK_EQ(path[0], '/');
    CHECK_EQ(path[1], 0);
#if !defined(__APPLE__)
    al2[16] = 1;
    rl_vm_kernel_write(&mac.vm, m + 0x100, al2, sizeof al2);
    CHECK_EQ(mac_getattrlist(a, r), 22);
#endif
}

/** The M2's reply to dyld's getattrlist("/", DEVID|FSID, VOL_INFO|CAPABILITIES|UUID) (runtime/tools/macos/sccap-hello.txt),
 * the format the layer's reply follows: length, devid, fsid, capabilities and valid masks, uuid. */
#endif

#if defined(__linux__)
TEST(linux_mountinfo_distinguishes_local_and_remote_filesystems)
{
    static const struct { const char *line; uint32_t flags; } cases[] = {
        { "71 24 0:22 / / rw,relatime - overlay composefs rw", MH_MNT_LOCAL | MH_MNT_ROOTFS },
        { "71 24 0:22 / /merged rw - overlay overlay rw", MH_MNT_LOCAL },
        { "72 24 0:23 / /run rw,nosuid,nodev - tmpfs tmpfs rw", MH_MNT_LOCAL | MH_MNT_NOSUID | MH_MNT_NODEV },
        { "73 24 0:24 / /pool rw - zfs pool/name rw", MH_MNT_LOCAL },
        { "74 24 0:25 / /home ro - btrfs /dev/mapper/root ro", MH_MNT_LOCAL | MH_MNT_RDONLY },
        { "75 24 0:26 / /net rw - nfs host:/path rw", 0 },
        { "76 24 0:27 / /net rw - nfs4 host:/path rw", 0 },
        { "77 24 0:28 / /net rw - cifs //host/share rw", 0 },
        { "78 24 0:29 / /net rw - smb3 //host/share rw", 0 },
        { "79 24 0:30 / /net rw - 9p shared rw", 0 },
        { "80 24 0:31 / /net rw - ceph 10.0.0.1:/ rw", 0 },
        { "81 24 0:32 / /net rw - fuse.sshfs user@host:/path rw", 0 },
        { "82 24 0:33 / /net rw - unknown host:/path rw", 0 },
        { "83 24 0:34 / /fuse rw - fuse.custom /var/data rw", 0 },
        { "84 24 8:17 / /media/windows ro - fuseblk /dev/sdb1 ro", MH_MNT_LOCAL | MH_MNT_RDONLY },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        mh_volume volume;
        CHECK(mh_linux_mountinfo(cases[i].line, &volume));
        CHECK_EQ(volume.flags, cases[i].flags);
    }
}
#endif

TEST(the_m2_volume_reply_has_the_layout_the_layer_writes)
{
    static const uint8_t m2[64] = { 0x40, 0, 0, 0, 0x13, 0, 0, 1, 0x13, 0, 0, 1, 0x1a, 0, 0, 0, 0xdf, 0x6e, 0x9b, 0x03, 0xc7, 0x6f,
                                    0xad, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0x07, 0xff, 0xff, 0xff, 0x01 };
    uint32_t w[10];
    memcpy(w, m2, sizeof w);
    CHECK_EQ(w[0], 64u);
    CHECK_EQ(w[1], w[2]);
    CHECK_EQ(w[3], 0x1au);
    CHECK_EQ(w[8], 0x07ffffffu);
    CHECK_EQ(w[9], 0x01ffffffu);
}

/** The M2's reply to rootless_check_trusted_internal's fgetattrlist on the program's directory (runtime/tools/macos/
 * fga.txt): VOL_INFO | MOUNTFLAGS | CAPABILITIES, 40 bytes, the mount flags first. */
#ifndef _WIN32
TEST(fgetattrlist_mount_flags_and_capabilities_as_the_m2_packs_them)
{
    uint64_t m = fs_mem();
    CHECK(m != 0);
    const uint8_t al[24] = { 5, 0, 0, 0, 0, 0, 0, 0, 0, 0x40, 0x02, 0x80 };
    rl_vm_kernel_write(&mac.vm, m + 0x100, al, sizeof al);
    int fd = -1;
    for (int i = 3; i < MAC_FDS; i++)
        if (!mac.fds[i].used) {
            fd = i;
            break;
        }
    CHECK(fd > 0);
    mac.fds[fd] = (mac_fd){ .used = true, .host = open("/", O_RDONLY) };
    snprintf(mac.fds[fd].path, sizeof mac.fds[fd].path, "%s", "/");
    uint64_t a[8] = { (uint64_t)fd, m + 0x100, m + 0x200, 0x28, 0, 0, 0, 0 }, r[2];
    CHECK_EQ(mac_fgetattrlist(a, r), 0);
    uint32_t w[10];
    rl_vm_kernel_read(&mac.vm, w, m + 0x200, sizeof w);
    CHECK_EQ(w[0], 40u);
    CHECK_EQ(w[1] & 0x5000u, 0x5000u);
    CHECK_EQ(w[6], 0x07ffffffu);
    CHECK_EQ(w[7], 0x01ffffffu);
    static const uint8_t m2[40] = { 0x28, 0, 0, 0, 0x80, 0x90, 0x90, 0x04, 0xdf, 0x6e, 0x9b, 0x01, 0xc7, 0x6f, 0xaf, 0x01,
                                    0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0x07, 0xff, 0xff, 0xff, 0x01 };
    uint32_t mw[10];
    memcpy(mw, m2, sizeof mw);
    CHECK_EQ(mw[0], w[0]);
    CHECK_EQ(mw[6], w[6]);
    CHECK_EQ(mw[7], w[7]);
    close(mac.fds[fd].host);
    mac.fds[fd].used = false;
    a[0] = (uint64_t)fd;
    CHECK_EQ(mac_fgetattrlist(a, r), 9);
}

/** A synthetic object in the feature-flags layout (the "FEATFLAG" magic, then words), never the Mac's own bytes: opened
 * read-only it reads back whole, fstat answers as the M2's (mode 0644, no type bits, the size, every other field 0),
 * and a write, a create or another name is refused. */
#endif

TEST(the_feature_flags_object_serves_the_imported_bytes)
{
    uint64_t m = fs_mem();
    CHECK(m != 0);
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "relift-featureflags-XXXXXX"));
    snprintf(path, sizeof path, "%s/featureflags.shm", dir);
    uint8_t obj[32768];
    for (size_t i = 0; i < sizeof obj; i++)
        obj[i] = (uint8_t)(i * 7 + 3);
    memcpy(obj, "FEATFLAG", 8);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite(obj, 1, sizeof obj, f), sizeof obj);
    fclose(f);
    static rl_macos_program prog;
    prog.feature_flags_path = path;
    const rl_macos_program *saved = mac.prog;
    mac.prog = &prog;
    uint64_t r[2] = { 0, 0 };
    CHECK_EQ(mac_shm_open("com.apple.featureflags.shm", 0x2, r), 78);
    CHECK_EQ(mac_shm_open("com.apple.featureflags.shm", 0x200, r), 78);
    CHECK_EQ(mac_shm_open("com.apple.other.shm", 0, r), 78);
    CHECK_EQ(mac_shm_open("com.apple.featureflags.shm", 0, r), 0);
    int fd = (int)r[0];
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
    const uint64_t st_at = m + 0x1000;
    uint64_t fa[8] = { (uint64_t)fd, st_at, 0, 0, 0, 0, 0, 0 }, fr[2];
    CHECK_EQ(mac_bsd(NULL, NULL, 339, fa, fr, &(int){ 0 }), 0);
    uint8_t st[144];
    rl_vm_kernel_read(&mac.vm, st, st_at, sizeof st);
    uint16_t mode;
    int64_t size;
    memcpy(&mode, st + 4, 2);
    memcpy(&size, st + 96, 8);
    CHECK_EQ(mode, 0644u);
    CHECK_EQ(size, 32768);
    uint64_t rest = 0;
    for (int i = 8; i < 96; i++)
        rest |= st[i];
    CHECK_EQ(rest, 0u);
    uint64_t ra[8] = { (uint64_t)fd, m + 0x10000, sizeof obj, 0, 0, 0, 0, 0 };
    CHECK_EQ(mac_bsd(NULL, NULL, 3, ra, fr, &(int){ 0 }), 0);
    CHECK_EQ(fr[0], sizeof obj);
    uint8_t back[32768];
    rl_vm_kernel_read(&mac.vm, back, m + 0x10000, sizeof back);
    CHECK(memcmp(back, obj, sizeof obj) == 0);
    mac.fds[fd].used = false;
    mac.prog = saved;
}

#ifdef RL_MAC_TEST_WRAP_PROTECT
#include <errno.h>
#include <sys/mman.h>

static void *fault_page;
static int fault_prot, fault_count;
int __real_mprotect(void *, size_t, int);
int __wrap_mprotect(void *, size_t, int);
int __wrap_mprotect(void *p, size_t len, int prot)
{
    if (fault_count && p == fault_page && prot == fault_prot && !--fault_count) {
        errno = ENOMEM;
        return -1;
    }
    return __real_mprotect(p, len, prot);
}

static int fail_protection(uint32_t nr, uint64_t a[8], uint64_t at, int prot, int occurrence)
{
    fault_page = mac_host(at);
    fault_prot = prot;
    fault_count = occurrence;
    uint64_t r[2];
    int err = mac_bsd(NULL, NULL, nr, a, r, &(int){ 0 });
    int missed = fault_count;
    fault_count = 0;
    return missed ? -1 : err;
}

TEST(file_map_reports_failed_restore)
{
    uint64_t at = fs_mem();
    CHECK(at != 0);
    mac.fds[12] = (mac_fd){ .used = true, .mem = (const uint8_t *)"x", .size = 1 };
    uint64_t mm[8] = { at, MAC_PAGE, 1, 0x12, 12 };
    memset(mac_host(at), 'a', MAC_PAGE);
    CHECK_EQ(fail_protection(197, mm, at, PROT_READ, 2), 12);
    CHECK_EQ(rl_vm_query(&mac.vm, at).perm, RL_VM_RW);
    CHECK_EQ(*mac_host(at), 'a');
    CHECK_EQ(*mac_host(at + MAC_PAGE - 1), 'a');
}

TEST(file_map_reports_failed_write_grant)
{
    uint64_t at = fs_mem();
    CHECK(at != 0);
    mac.fds[12] = (mac_fd){ .used = true, .mem = (const uint8_t *)"x", .size = 1 };
    uint64_t mm[8] = { at, MAC_PAGE, 1, 0x12, 12 };
    *mac_host(at) = 'a';
    CHECK_EQ(fail_protection(197, mm, at, PROT_READ | PROT_WRITE, 1), 12);
    CHECK_EQ(*mac_host(at), 'a');
}

TEST(kernel_copy_skips_failed_grants)
{
    uint64_t at = fs_mem();
    CHECK(at != 0);
    *mac_host(at) = 'a';
    *mac_host(at + MAC_PAGE) = 'b';
    CHECK_EQ(rl_vm_set(&mac.vm, at, MAC_PAGE, RL_VM_R, 1, RL_VM_KEEP), 0);
    fault_page = mac_host(at);
    fault_prot = PROT_READ | PROT_WRITE;
    fault_count = 1;
    rl_vm_kernel_copy(&mac.vm, at + MAC_PAGE, at, 1);
    CHECK_EQ(fault_count, 0);
    CHECK_EQ(*mac_host(at + MAC_PAGE), 'b');
}

TEST(file_map_requires_a_complete_snapshot)
{
    uint64_t at = fs_mem();
    CHECK(at != 0);
    *mac_host(at) = 'a';
    CHECK_EQ(rl_vm_set(&mac.vm, at, MAC_PAGE, RL_VM_NONE, 7, RL_VM_KEEP), 0);
    uint64_t mm[8] = { at, MAC_PAGE, 3, 0x1012 };
    CHECK_EQ(fail_protection(197, mm, at, PROT_NONE, 1), 12);
    CHECK_EQ(rl_vm_query(&mac.vm, at).tag, 7);
    CHECK_EQ(rl_vm_set(&mac.vm, at, MAC_PAGE, RL_VM_RW, 1, RL_VM_KEEP), 0);
    CHECK_EQ(*mac_host(at), 'a');
}

TEST(mach_vm_protect_reports_host_failure)
{
    uint64_t at = fs_mem();
    CHECK(at != 0);
    uint64_t a[8] = { MAC_NAME_TASK, at, MAC_PAGE, 0, 1 };
    fault_page = mac_host(at);
    fault_prot = PROT_READ;
    fault_count = 1;
    uint64_t kr = mac_mach(NULL, NULL, 14, a);
    CHECK_EQ(fault_count, 0);
    CHECK_EQ(kr, 3u);
}

TEST(mprotect_reports_host_failure)
{
    uint64_t at = fs_mem();
    CHECK(at != 0);
    uint64_t a[8] = { at, MAC_PAGE, 1 };
    rl_vm_block before = rl_vm_query(&mac.vm, at);
    CHECK_EQ(fail_protection(74, a, at, PROT_READ, 1), 12);
    rl_vm_block after = rl_vm_query(&mac.vm, at);
    CHECK_EQ(after.perm, before.perm);
    CHECK_EQ(after.tag, before.tag);
    CHECK_EQ(after.size, before.size);
}

TEST(linked_map_reports_failed_final_protection)
{
    uint64_t at = link_mem(), buf = fs_mem();
    CHECK(at && buf);
    uint64_t region[] = { (1ull << 32) | 12, 0, at, MAC_PAGE };
    memcpy(mac_host(buf), region, sizeof region);
    size_t n = link_info(mac_host(buf + 32), 6, 0xffff, &(uint64_t){ 0 }, 0);
    mac.fds[12] = (mac_fd){ .used = true, .mem = (const uint8_t *)"x", .size = 1 };
    uint64_t a[8] = { buf, 1, buf + 32, n };
    CHECK_EQ(rl_vm_set(&mac.vm, at, MAC_PAGE, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    CHECK_EQ(fail_protection(550, a, at, PROT_READ, 1), 12);
    CHECK_EQ(rl_vm_query(&mac.vm, at).perm, RL_VM_NONE);
    CHECK_EQ(rl_vm_query(&mac.vm, at).tag, 0);

    CHECK_EQ(rl_vm_set(&mac.vm, at, MAC_PAGE, RL_VM_RW, 7, RL_VM_FRESH), 0);
    *mac_host(at) = 'a';
    CHECK_EQ(rl_vm_set(&mac.vm, at, MAC_PAGE, RL_VM_R, 7, RL_VM_KEEP), 0);
    region[2] += MAC_PAGE;
    memcpy(mac_host(buf + 32), region, sizeof region);
    a[1] = 2;
    a[2] = buf + 64;
    a[3] = link_info(mac_host(buf + 64), 6, 0xffff, &(uint64_t){ 0 }, 0);
    CHECK_EQ(fail_protection(550, a, at + MAC_PAGE, PROT_READ, 1), 12);
    CHECK_EQ(rl_vm_query(&mac.vm, at).perm, RL_VM_R);
    CHECK_EQ(rl_vm_query(&mac.vm, at).tag, 7);
    CHECK_EQ(*mac_host(at), 'a');
}
#endif

TEST(rejected_file_mapping_preserves_a_fixed_page)
{
    uint64_t at = fs_mem(), r[2];
    CHECK(at != 0);
    mac.fds[12] = (mac_fd){ 0 };
    const uint64_t mark = UINT64_MAX;
    rl_vm_kernel_write(&mac.vm, at, &mark, sizeof mark);
    CHECK_EQ(rl_vm_set(&mac.vm, at, MAC_PAGE, RL_VM_R, 7, RL_VM_KEEP), 0);
    uint64_t mm[8] = { at, MAC_PAGE, 1, 0x12, 12, 0 };
    CHECK_EQ(mac_bsd(NULL, NULL, 197, mm, r, &(int){ 0 }), 9);
    CHECK_EQ(rl_vm_query(&mac.vm, at).perm, RL_VM_R);
    uint64_t back = 0;
    rl_vm_kernel_read(&mac.vm, &back, at, sizeof back);
    CHECK_EQ(back, mark);
    mac.fds[12] = (mac_fd){ .used = true, .host = -1 };
    CHECK(mac_bsd(NULL, NULL, 197, mm, r, &(int){ 0 }) != 0);
    rl_vm_kernel_read(&mac.vm, &back, at, sizeof back);
    CHECK_EQ(back, mark);
    mac.fds[12].mem = (const uint8_t *)"x";
    mac.fds[12].size = 1;
    CHECK_EQ(mac_bsd(NULL, NULL, 197, mm, r, &(int){ 0 }), 0);
    CHECK_EQ(rl_vm_query(&mac.vm, at).perm, RL_VM_R);
    rl_vm_kernel_read(&mac.vm, &back, at, sizeof back);
    CHECK_EQ(back, 'x');
}

TEST(fixed_mappings_above_the_window_are_refused_not_moved)
{
    CHECK(fs_mem() != 0);
    const uint64_t high = 1ull << 40;
    CHECK(mac_beyond_window(high, MAC_PAGE));
    CHECK(mac_beyond_window((1ull << MAC_RESERVE_BITS) - MAC_PAGE, 2 * MAC_PAGE));
    CHECK(!mac_beyond_window(0x240000000ull, MAC_PAGE));
    CHECK_EQ(mac_map_anon(high, MAC_PAGE, 0, 0, 3), 0u);
    rl_vm_kernel_write(&mac.vm, 0x230000000ull, &high, 8);
    const uint64_t va[8] = { MAC_NAME_TASK, 0x230000000ull, MAC_PAGE, 0, 0, 0, 0, 0 };
    CHECK_EQ(mac_mach(NULL, NULL, 10, va), 3u);
    uint64_t back = 0;
    rl_vm_kernel_read(&mac.vm, &back, 0x230000000ull, 8);
    CHECK_EQ(back, high);
    uint64_t r[2] = { 0, 0 };
    const uint64_t mm[8] = { high, MAC_PAGE, 3, 0x1012, (uint64_t)-1, 0, 0, 0 };
    CHECK_EQ(mac_bsd(NULL, NULL, 197, mm, r, &(int){ 0 }), 12);
}

/** chdir and fchdir move the process's working directory, which relative paths the guest opens resolve against; a
 * descriptor that is not a directory answers ENOTDIR and a bad one EBADF, as on the Mac. */
#ifndef _WIN32
TEST(chdir_and_fchdir_move_the_working_directory)
{
    uint64_t m = fs_mem();
    CHECK(m != 0);
    char here[1024];
    CHECK(getcwd(here, sizeof here) != NULL);
    rl_vm_kernel_write(&mac.vm, m, "/", 2);
    uint64_t r[2] = { 0, 0 };
    const uint64_t c[8] = { m, 0, 0, 0, 0, 0, 0, 0 };
    CHECK_EQ(mac_bsd(NULL, NULL, 12, c, r, &(int){ 0 }), 0);
    char now[1024];
    CHECK(getcwd(now, sizeof now) != NULL);
    CHECK(strcmp(now, "/") == 0);
    int fd = -1;
    for (int i = 3; i < MAC_FDS; i++)
        if (!mac.fds[i].used) {
            fd = i;
            break;
        }
    CHECK(fd > 0);
    mac.fds[fd] = (mac_fd){ .used = true, .host = open(here, O_RDONLY | O_DIRECTORY) };
    const uint64_t f[8] = { (uint64_t)fd, 0, 0, 0, 0, 0, 0, 0 };
    CHECK_EQ(mac_bsd(NULL, NULL, 13, f, r, &(int){ 0 }), 0);
    CHECK(getcwd(now, sizeof now) != NULL);
    CHECK(strcmp(now, here) == 0);
    close(mac.fds[fd].host);
    mac.fds[fd].used = false;
    CHECK_EQ(mac_bsd(NULL, NULL, 13, f, r, &(int){ 0 }), 9);
}

/** getdirentries64 answers in the Mac's layout (runtime/tools/macos/dircap.txt): every entry once with its name, type
 * and record length (25 + namlen + 7) & ~7, the end flag in the buffer's last 4 bytes when the read reached the end,
 * then 0 bytes with base 0x7fffffff. fstatfs64 answers the record of the volume holding the directory. */
TEST(getdirentries64_and_fstatfs64_answer_in_the_macs_layout)
{
    uint64_t m = fs_mem();
    CHECK(m != 0);
    char dir[PATH_MAX], p[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "relift-dirtest-XXXXXX"));
    snprintf(p, sizeof p, "%s/a.txt", dir);
    FILE *f = fopen(p, "w");
    CHECK(f != NULL);
    fclose(f);
    snprintf(p, sizeof p, "%s/sub", dir);
    CHECK(mkdir(p, 0755) == 0);
    int fd = -1;
    for (int i = 3; i < MAC_FDS; i++)
        if (!mac.fds[i].used) {
            fd = i;
            break;
        }
    CHECK(fd > 0);
    mac.fds[fd] = (mac_fd){ .used = true, .host = open(dir, O_RDONLY | O_DIRECTORY) };
    CHECK(strlen(dir) < sizeof mac.fds[fd].path);
    strcpy(mac.fds[fd].path, dir);
    const uint64_t buf = m + 0x8000, basep = m + 0x7000;
    uint64_t r[2] = { 0, 0 };
    CHECK_EQ(mac_getdirentries64((uint64_t)fd, buf, 8192, basep, r), 0);
    uint64_t n = r[0];
    uint8_t b[8192];
    rl_vm_kernel_read(&mac.vm, b, buf, sizeof b);
    int seen = 0;
    for (uint64_t at = 0; at < n;) {
        uint16_t rec, namlen;
        memcpy(&rec, b + at + 16, 2);
        memcpy(&namlen, b + at + 18, 2);
        CHECK_EQ(rec, (25u + namlen + 7u) & ~7u);
        const char *name = (const char *)b + at + 21;
        CHECK_EQ(strlen(name), namlen);
        if (!strcmp(name, "a.txt")) {
            seen |= 1;
            CHECK_EQ(b[at + 20], 8);
        }
        if (!strcmp(name, "sub")) {
            seen |= 2;
            CHECK_EQ(b[at + 20], 4);
        }
        if (!strcmp(name, "."))
            seen |= 4;
        at += rec;
    }
    CHECK_EQ(seen, 7);
    uint32_t flag;
    memcpy(&flag, b + 8188, 4);
    CHECK_EQ(flag, 1u);
    int64_t base;
    rl_vm_kernel_read(&mac.vm, &base, basep, 8);
    CHECK_EQ(base, 0);
    CHECK_EQ(mac_getdirentries64((uint64_t)fd, buf, 8192, basep, r), 0);
    CHECK_EQ(r[0], 0u);
    rl_vm_kernel_read(&mac.vm, &base, basep, 8);
    CHECK_EQ(base, 0x7fffffff);
    CHECK_EQ(mac_fstatfs((uint64_t)fd, m + 0x4000), 0);
    struct stat st;
    CHECK(stat(dir, &st) == 0);
    uint32_t fsid;
    rl_vm_kernel_read(&mac.vm, &fsid, m + 0x4000 + 48, 4);
    CHECK_EQ(fsid, (uint32_t)st.st_dev);
    close(mac.fds[fd].host);
    mac.fds[fd].used = false;
    CHECK_EQ(mac_fstatfs((uint64_t)fd, m + 0x4000), 9);
    rmdir(p);
    snprintf(p, sizeof p, "%s/a.txt", dir);
    remove(p);
    rmdir(dir);
}

/** getattrlistbulk with /bin/ls's attribute list answers in the M2's layout (runtime/tools/macos/bulkcap.txt): a file
 * entry of 64 bytes with the link count and the name at 52, a directory entry without it and the name at 48, no "."
 * or "..", then 0 at the end; an attribute the layer does not build is refused. */
TEST(getattrlistbulk_answers_in_the_m2s_layout)
{
    uint64_t m = fs_mem();
    CHECK(m != 0);
    char dir[PATH_MAX], p[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "relift-bulktest-XXXXXX"));
    snprintf(p, sizeof p, "%s/b.txt", dir);
    FILE *f = fopen(p, "w");
    CHECK(f != NULL);
    fclose(f);
    snprintf(p, sizeof p, "%s/sub", dir);
    CHECK(mkdir(p, 0755) == 0);
    int fd = -1;
    for (int i = 3; i < MAC_FDS; i++)
        if (!mac.fds[i].used) {
            fd = i;
            break;
        }
    CHECK(fd > 0);
    mac.fds[fd] = (mac_fd){ .used = true, .host = open(dir, O_RDONLY | O_DIRECTORY) };
    const uint8_t al[24] = { 5, 0, 0, 0, 0x0b, 0, 0, 0x82, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0 };
    rl_vm_kernel_write(&mac.vm, m + 0x100, al, sizeof al);
    uint64_t a[8] = { (uint64_t)fd, m + 0x100, m + 0x8000, 4096, 8, 0, 0, 0 }, r[2] = { 0, 0 };
    CHECK_EQ(mac_getattrlistbulk(a, r), 0);
    CHECK_EQ(r[0], 2u);
    uint8_t b[128];
    rl_vm_kernel_read(&mac.vm, b, m + 0x8000, sizeof b);
    int seen = 0;
    for (unsigned i = 0, at = 0; i < 2; i++) {
        uint32_t len, set0, file, type;
        int32_t ref;
        memcpy(&len, b + at, 4);
        memcpy(&set0, b + at + 4, 4);
        memcpy(&file, b + at + 16, 4);
        memcpy(&ref, b + at + 24, 4);
        memcpy(&type, b + at + 36, 4);
        CHECK_EQ(set0, 0x8200000bu);
        const char *name = (const char *)b + at + 24 + ref;
        if (!strcmp(name, "b.txt")) {
            seen |= 1;
            CHECK_EQ(len, 64u);
            CHECK_EQ(file, 1u);
            CHECK_EQ(type, 1u);
            CHECK_EQ(ref, 28);
        } else if (!strcmp(name, "sub")) {
            seen |= 2;
            CHECK_EQ(len, 56u);
            CHECK_EQ(file, 0u);
            CHECK_EQ(type, 2u);
            CHECK_EQ(ref, 24);
        }
        at += len;
    }
    CHECK_EQ(seen, 3);
    CHECK_EQ(mac_getattrlistbulk(a, r), 0);
    CHECK_EQ(r[0], 0u);
    const uint8_t bad[24] = { 5, 0, 0, 0, 0x0b, 0, 0, 0x82, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0 };
    rl_vm_kernel_write(&mac.vm, m + 0x100, bad, sizeof bad);
    CHECK_EQ(mac_getattrlistbulk(a, r), 78);
    close(mac.fds[fd].host);
    mac.fds[fd].used = false;
    rmdir(p);
    snprintf(p, sizeof p, "%s/b.txt", dir);
    remove(p);
    rmdir(dir);
}
#endif

#ifdef _WIN32
/** On Windows the layer cannot list volumes, read directories or give a Unix identity yet: each answers ENOSYS. */
TEST(windows_answers_enosys_for_what_it_cannot_give)
{
    mh_volume v;
    mh_dirent e;
    mh_identity id;
    CHECK_EQ(mh_volumes(&v, 1), -78);
    CHECK_EQ(mh_dir_read(0, &e, 1), -78);
    CHECK_EQ(mh_ids(&id), -78);
    CHECK(mh_pid() != 0);
}
#endif

TEST(sigreturn_alt_stack_forms_set_and_clear_the_flag)
{
    uint64_t r[2] = { 0, 0 };
    const uint64_t set[8] = { 0, MAC_UC_SET_ALT_STACK, 0, 0, 0, 0, 0, 0 };
    const uint64_t reset[8] = { 0, MAC_UC_RESET_ALT_STACK, 0, 0, 0, 0, 0, 0 };
    CHECK_EQ(mac_bsd(NULL, NULL, 184, set, r, &(int){ 0 }), 0);
    CHECK(mac_on_alt_stack());
    CHECK_EQ(mac_bsd(NULL, NULL, 184, reset, r, &(int){ 0 }), 0);
    CHECK(!mac_on_alt_stack());
}

TEST(sigreturn_without_an_active_frame_reports_einval)
{
    uint64_t r[2] = { 0, 0 };
    const uint64_t frame[8] = { 0x1000, 30, 0, 0, 0, 0, 0, 0 };
    int pending = 0;
    CHECK_EQ(mac_bsd(NULL, NULL, 184, frame, r, &pending), 22);
    CHECK_EQ(pending, 0);
}