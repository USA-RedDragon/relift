/**
 * @file test_macos.c
 * @brief The macOS layer's Mach semaphores: each semaphore_create makes its own object with a fresh port name and a
 * count of its own, and a wait blocks a real thread until another thread signals it (or its timeout, or the
 * semaphore's destruction).
 */
#include "mac_priv.h"
#include "relift/arm64/pac.h"
#include "runner.h"

#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <string.h>
#include <time.h>

enum {
    KERN_SUCCESS = 0,
    KERN_INVALID_NAME = 15,
    KERN_OPERATION_TIMED_OUT = 49,
};

static void fresh(void) { mac.next_port = 0x1003; }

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

TEST(brk_outside_the_range_is_left_to_the_stop_report)
{
    for (uint32_t imm = 0; imm < 0x10000; imm += 0x1111)
        if (imm < 0xB000 || imm > 0xBFFF)
            CHECK_EQ(mac_brk(NULL, NULL, imm), -1);
    CHECK_EQ(mac_brk(NULL, NULL, 0xAFFF), -1);
    CHECK_EQ(mac_brk(NULL, NULL, 0xC000), -1);
}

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
    clock_gettime(CLOCK_BOOTTIME, &up);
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
    CHECK_EQ(answered, 28u);
}

TEST(port_traps_answer_success_and_never_block)
{
    static const uint32_t port_traps[] = { 12, 18, 19, 21, 25, 41, 42 };
    const uint64_t a[8] = { 0x103, 0xa03, 0, 1, 0, 0, 0, 0 };
    for (unsigned i = 0; i < sizeof port_traps / sizeof *port_traps; i++)
        CHECK_EQ(mac_mach(NULL, NULL, port_traps[i], a), 0u);
}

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

TEST(csrctl_check_is_refused_and_crossarch_is_not_translated)
{
    const uint64_t check[8] = { 0, 0x16fdff0dcull, 4, 0, 0, 0, 0, 0 };
    CHECK_EQ(mac_csrctl(check), 1);
    CHECK_EQ(mac_crossarch_trap(), 45);
}
