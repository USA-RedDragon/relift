/**
 * @file test_nvn_marks.c
 * @brief The NVN layer's capture tracking by write marks (nvn_track_add_marks): pages a capture tracks are found
 * written from the marks guest stores set (t_write and guest_store stand for lifted stores and set them), not from
 * faults; exact and texture watches keep their faults; the layer's own writes mark through nvn_wrote; and the marks
 * check (debug.check_marks) finds a write that sets no mark.
 */
#include "nvn/nvn_astc.h"
#include "nvn/nvn_capture.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_watch.h"
#include "tc.h"

#include <pthread.h>
#include <string.h>
#if defined(__linux__)
#include <sys/mman.h>
#endif
#include <time.h>

/** @brief A guest store of n bytes of src at guest a with its marks, as lifted code makes one (n at most 64). */
static void guest_store(uint64_t a, const void *src, unsigned n)
{
    memcpy(hos.vm.base + a, src, n);
    rl_dirty_lifted(hos.vm.base, a, n);
}

static uint64_t marks_faults(void)
{
    uint64_t f, s;
    nvn_watch_stats(&f, &s);
    return f;
}

static uint64_t seen_pages, seen_lo, seen_hi;

static void seen_run(void *user, uint64_t addr, uint64_t size, bool fresh)
{
    (void)user;
    if (fresh)
        return;
    seen_pages += size / hos.vm.host_page;
    seen_lo = addr < seen_lo ? addr : seen_lo;
    seen_hi = addr + size > seen_hi ? addr + size : seen_hi;
}

/** @brief Pages of non-fresh runs one collect gives, with their bounds in seen_lo and seen_hi. */
static uint64_t collect_pages(void)
{
    seen_pages = 0;
    seen_lo = UINT64_MAX;
    seen_hi = 0;
    nvn_track_collect(seen_run, NULL);
    return seen_pages;
}

/**
 * @brief 32 host pages of a fresh heap, aligned to 16 host pages, tracked by marks and collected once (fresh); with
 * check, under the marks check from before that collect, which arms them all.
 */
static uint64_t marks_setup_as(bool check)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    if (!rl_dirty_on(&hos.vm) || !nvn_track_add_marks(at, 32 * hp))
        return 0;
    if (check)
        nvn_track_check_force(1);
    collect_pages();
    return at;
}

static uint64_t marks_setup(void) { return marks_setup_as(false); }

TEST(nvn_marks_the_harvest_advances_the_epoch_without_protection_calls)
{
    uint64_t before[3], after[3];
    nvn_watch_prot_counts(before);
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    uint64_t epoch = nvn_track_epoch(), p = at + 5 * hp;
    rl_st64(t_mem(), p + 8, 0x1122334455667788ull);
    rl_dirty_lifted(t_mem(), p + 8, 8);
    CHECK(nvn_track_page_dirty(p));
    nvn_track_harvest();
    CHECK(nvn_track_epoch() != epoch);
    seen_pages = 0;
    seen_lo = UINT64_MAX;
    seen_hi = 0;
    nvn_track_collect_taken(seen_run, NULL);
    CHECK_EQ(seen_pages, 1u);
    CHECK_EQ(seen_lo, p);
    nvn_watch_prot_counts(after);
    CHECK_EQ(after[2], before[2]);
    CHECK_EQ(after[0] + after[1], before[0] + before[1]);
    nvn_track_remove(at, 32 * hp);
}

TEST(nvn_marks_a_guest_store_to_a_tracked_page_is_taken_without_a_fault)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    uint64_t f0 = marks_faults();
    CHECK(!t_write(at + 5 * hp + 8, 3).faulted);
    CHECK(nvn_track_page_dirty(at + 5 * hp));
    CHECK(!nvn_track_page_dirty(at + 6 * hp));
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(seen_lo, at + 5 * hp);
    CHECK_EQ(marks_faults(), f0);
    CHECK(!nvn_track_page_dirty(at + 5 * hp));
    CHECK_EQ(collect_pages(), 0u);
    /* again, with no collect arming anything: still no fault */
    CHECK(!t_write(at + 5 * hp + 9, 4).faulted);
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(marks_faults(), f0);
    nvn_track_remove(at, 32 * hp);
}

TEST(nvn_marks_a_store_between_two_takes_lands_in_the_later_one_only)
{
    nvn_capture_force(1);
    uint64_t at = marks_setup(), hp = hos.vm.host_page, p = at + 3 * hp;
    CHECK(at != 0);
    memset(hos.vm.base + at, 0xa1, 32 * hp);
    nvn_track_dirty_all(at, 32 * hp);
    uint64_t t1 = nvn_capture_take(hos.vm.base);
    uint8_t v = 0x5b, b;
    guest_store(p + 16, &v, 1);
    uint64_t t2 = nvn_capture_take(hos.vm.base);
    v = 0x6c;
    guest_store(p + 16, &v, 1);
    nvn_capture_read(t1, hos.vm.base, p + 16, &b, 1);
    CHECK_EQ(b, 0xa1u);
    nvn_capture_read(t2, hos.vm.base, p + 16, &b, 1);
    CHECK_EQ(b, 0x5bu);
    uint64_t t3 = nvn_capture_take(hos.vm.base);
    nvn_capture_read(t3, hos.vm.base, p + 16, &b, 1);
    CHECK_EQ(b, 0x6cu);
    nvn_capture_read(t2, hos.vm.base, p + 16, &b, 1);
    CHECK_EQ(b, 0x5bu);
    nvn_track_remove(at, 32 * hp);
    nvn_capture_force(0);
}

TEST(nvn_marks_an_unaligned_store_across_a_page_boundary_dirties_both_host_pages)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    uint64_t v = 0x1122334455667788ull;
    guest_store(at + 2 * hp - 4, &v, 8);
    CHECK_EQ(collect_pages(), 2u);
    CHECK_EQ(seen_lo, at + hp);
    CHECK_EQ(seen_hi, at + 3 * hp);
    /* across a 4 KiB mark boundary: two marks, which on a 16 KiB host page are one host page */
    guest_store(at + 4 * hp + RL_DIRTY_PAGE - 4, &v, 8);
    uint64_t want = hp == RL_DIRTY_PAGE ? 2u : 1u;
    CHECK_EQ(collect_pages(), want);
    CHECK_EQ(seen_lo, at + 4 * hp);
    /* the last 4 KiB of a host page only: that host page */
    guest_store(at + 8 * hp - 8, &v, 8);
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(seen_lo, at + 7 * hp);
    nvn_track_remove(at, 32 * hp);
}

TEST(nvn_marks_the_layers_own_writes_dirty_the_page_but_are_no_guest_cpu_write)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, at + 4 * hp, hp));
    uint64_t since = nvn_watch_now(), f0 = marks_faults();
    bool was = nvn_watch_internal(true);
    nvn_st32(nvn_guest(hos.vm.base), at + 2 * hp + 4, 0xabcdu);
    memset(hos.vm.base + at + 3 * hp, 0x11, 64);
    nvn_wrote(nvn_guest(hos.vm.base), at + 3 * hp, 64);
    /* an exactly watched page faults as before, and the layer's write is still no guest CPU write */
    nvn_st64(nvn_guest(hos.vm.base), at + 4 * hp + 8, 1);
    nvn_watch_internal(was);
    CHECK_EQ(marks_faults(), f0 + 1);
    CHECK(!nvn_watch_cpu_after(at + 4 * hp, hp, since));
    CHECK_EQ(collect_pages(), 3u);
    CHECK_EQ(seen_lo, at + 2 * hp);
    CHECK_EQ(seen_hi, at + 5 * hp);
    /* a host buffer is not guest memory: nothing marked */
    uint8_t local[16];
    rl_st64(local, 0, 5);
    CHECK_EQ(collect_pages(), 0u);
    nvn_track_remove(at, 32 * hp);
}

TEST(nvn_marks_an_exact_watch_on_a_tracked_page_sees_each_cpu_write_after_a_gpu_write)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page, p = at + 6 * hp;
    CHECK(at != 0);
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, p, hp));
    CHECK(t_write(p + 8, 1).faulted == false);
    CHECK(nvn_watch_cpu_after(p, hp, w.stamp));
    collect_pages();
    /* the GPU writes now; the collect armed the page again, so the CPU's next write is seen after it */
    nvn_watch_touch(p, hp);
    uint64_t gpu = nvn_watch_now();
    CHECK(!nvn_watch_cpu_after(p, hp, gpu));
    collect_pages();
    CHECK(!nvn_watch_cpu_after(p, hp, gpu));
    CHECK(!t_write(p + 16, 2).faulted);
    CHECK(nvn_watch_cpu_after(p, hp, gpu));
    nvn_track_remove(at, 32 * hp);
}

#if defined(__linux__)
/** @brief Model a concurrent shadow allocation while a guest page is away. The hint makes the race deterministic. */
static void allocate_during_move(const uint8_t *dst, void *user)
{
    uint8_t *guest = user;
    size_t hp = hos.vm.host_page;
    void *shadow = mmap(guest, hp, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(dst != guest);
    CHECK(shadow != MAP_FAILED);
    CHECK(shadow != guest);
    if (shadow != MAP_FAILED)
        munmap(shadow, hp);
    *(uint8_t *)dst = 42;
}

static void allocate_during_run(const uint8_t *dst, uint64_t guest, uint64_t n, void *user)
{
    (void)user;
    for (uint64_t i = 0; i < n; i += hos.vm.host_page)
        allocate_during_move(dst + i, hos.vm.base + guest + i);
}

TEST(nvn_marks_scratch_moves_keep_guest_addresses_reserved)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at, 3 * hp));
    CHECK(nvn_track_write_quiet(at, allocate_during_move, hos.vm.base + at));
    CHECK(nvn_track_write_quiet_range(at + hp, 2 * hp, allocate_during_run, NULL));
    for (unsigned i = 0; i < 3; i++)
        CHECK_EQ(hos.vm.base[at + i * hp], 42);
    nvn_track_remove(at, 32 * hp);
}
#endif

TEST(nvn_marks_repeated_texture_decodes_see_each_rewrite)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page, p = at + 8 * hp;
    CHECK(at != 0);
    /* A constant-colour ASTC block. Each refresh starts its ordinary texture watch before reading. */
    uint8_t block[16] = { 0xfc, 0xfd, 255, 255, 255, 255, 255, 255 }, texels[5 * 5 * 4];
    nvn_watch w;
    for (unsigned i = 1; i <= 3; i++) {
        block[9] = (uint8_t)i;
        uint64_t before = marks_faults();
        guest_store(p, block, sizeof block);
        if (i > 1) {
            CHECK(marks_faults() > before);
            CHECK(nvn_watch_changed(&w));
        }
        CHECK(nvn_watch_start(&w, p, hp));
        nvn_astc_block(5, 5, false, hos.vm.base + p, texels);
        CHECK_EQ(texels[0], i);
        collect_pages();
        CHECK(!nvn_watch_changed(&w));
    }
    nvn_track_remove(at, 32 * hp);
}

TEST(nvn_marks_texture_watches_over_tracked_pages_keep_their_order_against_gpu_writes)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    nvn_watch a, b;
    CHECK(nvn_watch_start(&a, at + 8 * hp, 2 * hp));
    CHECK(nvn_watch_start(&b, at + 12 * hp, 2 * hp));
    collect_pages();
    CHECK(!nvn_watch_changed(&a));
    CHECK(!nvn_watch_changed(&b));
    /* the guest rewrites a's bytes: a is read again at its next use, b is not */
    CHECK(!t_write(at + 9 * hp + 3, 9).faulted);
    CHECK(nvn_watch_changed(&a));
    CHECK(nvn_watch_cpu_changed(&a));
    CHECK(!nvn_watch_changed(&b));
    /* a GPU write, then a guest store: changed, and by the CPU */
    nvn_watch_touch(at + 12 * hp, hp);
    CHECK(nvn_watch_changed(&b));
    CHECK(!nvn_watch_cpu_changed(&b));
    CHECK(!t_write(at + 13 * hp, 1).faulted);
    CHECK(nvn_watch_cpu_changed(&b));
    /* a guest store, then a GPU write, on a fresh watch: changed by the CPU too */
    CHECK(nvn_watch_start(&b, at + 12 * hp, 2 * hp));
    CHECK(!t_write(at + 12 * hp + 5, 1).faulted);
    nvn_watch_touch(at + 12 * hp, hp);
    CHECK(nvn_watch_changed(&b));
    CHECK(nvn_watch_cpu_changed(&b));
    /* and the capture took every page written */
    CHECK_EQ(collect_pages(), 3u);
    nvn_track_remove(at, 32 * hp);
}

TEST(nvn_marks_forced_off_tracks_by_faults_again)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    nvn_track_marks_force(0);
    CHECK(nvn_track_add_marks(at, 32 * hp));
    collect_pages();
    uint64_t f0 = marks_faults();
    CHECK(!t_write(at + 5 * hp + 8, 3).faulted);
    CHECK_EQ(marks_faults(), f0 + 1);
    CHECK_EQ(collect_pages(), 1u);
    nvn_track_marks_force(-1);
    nvn_track_remove(at, 32 * hp);
}

enum { MW_WRITERS = 4, MW_SLOTS = 64, MW_TAKES = 3000 };

/** @brief The threaded test: each writer's slots (8-byte words spread over the pages) and the value it last finished. */
static struct {
    uint64_t at;
    uint64_t done[MW_WRITERS][MW_SLOTS];
    uint64_t shadow[MW_WRITERS][MW_SLOTS];
    int stop;
} mw;

static uint64_t mw_addr(int w, int s)
{
    uint64_t hp = hos.vm.host_page;
    return mw.at + (uint64_t)((s * MW_WRITERS + w) % 32) * hp + (uint64_t)(s * MW_WRITERS + w) * 8 % hp / 8 * 8;
}

static void *mw_writer(void *arg)
{
    int w = (int)(intptr_t)arg;
    for (uint64_t v = 1; !__atomic_load_n(&mw.stop, __ATOMIC_ACQUIRE); v++)
        for (int s = 0; s < MW_SLOTS; s++) {
            uint64_t a = mw_addr(w, s);
            __atomic_store_n((uint64_t *)(void *)(hos.vm.base + a), v, __ATOMIC_RELAXED);
            rl_dirty_lifted(hos.vm.base, a, 8);
            __atomic_store_n(&mw.done[w][s], v, __ATOMIC_RELEASE);
        }
    return NULL;
}

static void mw_run(void *user, uint64_t addr, uint64_t size, bool fresh)
{
    (void)user;
    (void)fresh;
    for (int w = 0; w < MW_WRITERS; w++)
        for (int s = 0; s < MW_SLOTS; s++) {
            uint64_t a = mw_addr(w, s);
            if (a >= addr && a < addr + size)
                mw.shadow[w][s] = __atomic_load_n((uint64_t *)(void *)(hos.vm.base + a), __ATOMIC_RELAXED);
        }
}

/**
 * Writers store and mark while takes run: after each take, every slot's copy holds at least the value its writer had
 * finished storing (and marking) before the take began. No store is lost to a take that raced it.
 */
static void check_concurrent_takes(bool faults)
{
    if (faults)
        nvn_track_marks_force(0);
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    nvn_track_marks_force(-1);
    CHECK(at != 0);
    memset(&mw, 0, sizeof mw);
    mw.at = at;
    memset(hos.vm.base + at, 0, 32 * hp);
    nvn_track_dirty_all(at, 32 * hp);
    nvn_track_collect(mw_run, NULL);
    pthread_t th[MW_WRITERS];
    for (int w = 0; w < MW_WRITERS; w++)
        CHECK_EQ(pthread_create(&th[w], NULL, mw_writer, (void *)(intptr_t)w), 0);
    /* takes start once every writer is running: takes that finish before they get going prove nothing */
    for (int w = 0; w < MW_WRITERS; w++)
        while (__atomic_load_n(&mw.done[w][0], __ATOMIC_ACQUIRE) < 2)
            ;
    static uint64_t before[MW_WRITERS][MW_SLOTS];
    uint64_t lost = 0;
    for (int t = 0; t < MW_TAKES; t++) {
        for (int w = 0; w < MW_WRITERS; w++)
            for (int s = 0; s < MW_SLOTS; s++)
                before[w][s] = __atomic_load_n(&mw.done[w][s], __ATOMIC_ACQUIRE);
        nvn_track_collect(mw_run, NULL);
        for (int w = 0; w < MW_WRITERS; w++)
            for (int s = 0; s < MW_SLOTS; s++)
                lost += mw.shadow[w][s] < before[w][s];
    }
    __atomic_store_n(&mw.stop, 1, __ATOMIC_RELEASE);
    for (int w = 0; w < MW_WRITERS; w++)
        pthread_join(th[w], NULL);
    nvn_track_collect(mw_run, NULL);
    for (int w = 0; w < MW_WRITERS; w++)
        for (int s = 0; s < MW_SLOTS; s++)
            lost += mw.shadow[w][s] != mw.done[w][s];
    CHECK_EQ(lost, 0u);
    CHECK(mw.done[0][0] > 1);
    nvn_track_remove(at, 32 * hp);
}

TEST(nvn_marks_no_store_is_lost_to_takes_running_beside_it) { check_concurrent_takes(false); }

TEST(nvn_faults_no_store_is_lost_to_takes_running_beside_it) { check_concurrent_takes(true); }

/*
 * The deterministic cases force the interleavings the stress test only hits by chance. Each pauses one path inside its
 * window (nvn_track_fault_window_hook) with its flags changed and its protection not yet, and runs a collector then.
 * With the protection groups, the collector waits for the pause (the hook's WAIT point lets it go on); without them it
 * rearms the page first and the paused path then opens it: writable, F_ON set, F_DIRTY clear, and every later write lost.
 */
static int paused_at, pause_on, resume_pause;

static void pause_in_window(int at)
{
    if (at == NVN_WINDOW_WAIT) {
        __atomic_store_n(&resume_pause, 1, __ATOMIC_RELEASE);
        return;
    }
    if (at != pause_on)
        return;
    __atomic_store_n(&paused_at, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&resume_pause, __ATOMIC_ACQUIRE))
        ;
}

static void *take_during_pause(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&paused_at, __ATOMIC_ACQUIRE))
        ;
    collect_pages();
    /* never waited for the pause (the old behavior): let it go on now */
    __atomic_store_n(&resume_pause, 1, __ATOMIC_RELEASE);
    return NULL;
}

/** @brief One tracked, armed, fault tracked page at a 16 page boundary: collected once, armed, no mark tracking. */
static uint64_t faults_setup(uint64_t pages)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    nvn_track_marks_force(0);
    if (!nvn_track_add(at, pages * hp))
        at = 0;
    nvn_track_marks_force(-1);
    collect_pages();
    return at;
}

/**
 * @brief After the paused path and a collector have both run: a write to the page, and then another, is seen by the
 * next take (a page left writable with no dirty bit shows as a take that sees nothing).
 */
static void check_write_is_seen(uint64_t at)
{
    CHECK(!t_write(at, 5).faulted);
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(seen_lo, at);
    CHECK(!t_write(at + 8, 6).faulted);
    CHECK_EQ(collect_pages(), 1u);
}

TEST(nvn_watch_report_splits_protection_sites_and_fault_kinds)
{
    uint64_t at = faults_setup(32), hp = hos.vm.host_page;
    nvn_watch w;
    char report[512];
    nvn_watch_report(report, sizeof report, 1);
    CHECK(nvn_watch_start_exact(&w, at, hp));
    CHECK(!t_write(at, 1).faulted);
    CHECK(!t_write(at + 16 * hp, 2).faulted);
    nvn_watch_report(report, sizeof report, 1);
    CHECK(strstr(report, " line ") != NULL);
    CHECK(strstr(report, "plain 0.0, mirror 1.0, exact 0.0, exact mirror 1.0") != NULL);
    nvn_watch_report(report, sizeof report, 1);
    CHECK(strstr(report, " none;") != NULL);
    CHECK(strstr(report, "exact mirror 0.0") != NULL);
}

TEST(nvn_faults_a_late_open_cannot_undo_a_collectors_rearm)
{
    uint64_t at = faults_setup(1), hp = hos.vm.host_page;
    CHECK(at != 0);
    paused_at = resume_pause = 0;
    pause_on = NVN_WINDOW_OPEN;
    uint64_t w0 = nvn_track_prot_waits();
    pthread_t thread;
    nvn_track_fault_window_hook(pause_in_window);
    CHECK_EQ(pthread_create(&thread, NULL, take_during_pause, NULL), 0);
    CHECK(!t_write(at, 3).faulted);
    pthread_join(thread, NULL);
    nvn_track_fault_window_hook(NULL);
    check_write_is_seen(at);
    CHECK(nvn_track_prot_waits() > w0);
    nvn_track_remove(at, hp);
}

TEST(nvn_faults_a_release_cannot_be_undone_by_a_collectors_rearm)
{
    uint64_t at = faults_setup(1), hp = hos.vm.host_page;
    CHECK(at != 0);
    paused_at = resume_pause = 0;
    pause_on = NVN_WINDOW_RELEASE;
    uint64_t w0 = nvn_track_prot_waits();
    pthread_t thread;
    nvn_track_fault_window_hook(pause_in_window);
    CHECK_EQ(pthread_create(&thread, NULL, take_during_pause, NULL), 0);
    nvn_watch_release(at, hp);
    pthread_join(thread, NULL);
    nvn_track_fault_window_hook(NULL);
    check_write_is_seen(at);
    CHECK(nvn_track_prot_waits() > w0);
    nvn_track_remove(at, hp);
}

/** @brief Waits up to 20 s for *done, then joins: a thread still not done is a deadlock (left running; the check fails). */
static bool join_within(pthread_t t, int *done)
{
    struct timespec ts = { 0, 1000000 };
    for (int i = 0; i < 20000 && !__atomic_load_n(done, __ATOMIC_ACQUIRE); i++)
        nanosleep(&ts, NULL);
    bool ok = __atomic_load_n(done, __ATOMIC_ACQUIRE) != 0;
    if (ok)
        pthread_join(t, NULL);
    return ok;
}

static int writer_done, taker_done, nested_thread_done;

/* A fault on a page of a group a collector holds (paused inside its rearm) waits for it and goes on when it lets go. */
static void *write_during_pause(void *arg)
{
    uint64_t at = (uint64_t)(uintptr_t)arg;
    while (!__atomic_load_n(&paused_at, __ATOMIC_ACQUIRE))
        ;
    t_write(at + 3 * hos.vm.host_page, 7);
    __atomic_store_n(&writer_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void *watchdog_take(void *arg)
{
    (void)arg;
    collect_pages();
    __atomic_store_n(&taker_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

TEST(nvn_faults_a_fault_beside_a_held_group_waits_for_it_and_goes_on)
{
    uint64_t at = faults_setup(16), hp = hos.vm.host_page;
    CHECK(at != 0);
    CHECK(!t_write(at, 1).faulted);
    paused_at = resume_pause = writer_done = taker_done = 0;
    pause_on = NVN_WINDOW_ARM;
    pthread_t taker, writer;
    nvn_track_fault_window_hook(pause_in_window);
    CHECK_EQ(pthread_create(&writer, NULL, write_during_pause, (void *)(uintptr_t)at), 0);
    CHECK_EQ(pthread_create(&taker, NULL, watchdog_take, NULL), 0);
    /* the writer's fault waits at WAIT (which lets the collector go on); a hang is a deadlock */
    CHECK(join_within(writer, &writer_done));
    CHECK(join_within(taker, &taker_done));
    nvn_track_fault_window_hook(NULL);
    collect_pages();
    CHECK(!t_write(at + 3 * hp, 8).faulted);
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(seen_lo, at + 3 * hp);
    nvn_track_remove(at, 16 * hp);
}

/* A thread that faults while it holds the group itself (a store inside its own rearm hold) must not wait for itself. */
static uint64_t nested_page;
static int nested_done;

static void write_in_hold(int at)
{
    if (at != NVN_WINDOW_ARM || __atomic_exchange_n(&nested_done, 1, __ATOMIC_ACQ_REL))
        return;
    t_write(nested_page, 9);
}

static void *take_with_nested_fault(void *arg)
{
    (void)arg;
    nvn_track_fault_window_hook(write_in_hold);
    collect_pages();
    nvn_track_fault_window_hook(NULL);
    __atomic_store_n(&nested_thread_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

TEST(nvn_faults_a_fault_inside_its_own_hold_does_not_wait_for_itself)
{
    uint64_t at = faults_setup(16), hp = hos.vm.host_page;
    CHECK(at != 0);
    CHECK(!t_write(at, 1).faulted);
    nested_page = at + 5 * hp;
    nested_done = nested_thread_done = 0;
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, take_with_nested_fault, NULL), 0);
    CHECK(join_within(thread, &nested_thread_done));
    CHECK_EQ(nested_done, 1);
    nvn_track_remove(at, 16 * hp);
}

/** @brief A store into guest memory that sets no mark, catching the check's fault (as a writer that forgot nvn_wrote). */
static bool unmarked_write(uint64_t a, uint8_t v)
{
    bool faulted = false;
    rl_fault_catch fc;
    rl_fault_catch *prev = rl_fault_arm(&fc);
    if (RL_FAULT_SETJMP(fc.jb) == 0)
        ((volatile uint8_t *)hos.vm.base)[a] = v;
    else
        faulted = true;
    rl_fault_disarm(prev);
    return !faulted;
}

static uint64_t check_count(int i)
{
    uint64_t c[3];
    nvn_track_check_counts(c);
    return c[i];
}

/** @brief Three collects: the check resolves a fault two collects after its own. */
static void check_settle(void)
{
    for (int i = 0; i < 3; i++)
        collect_pages();
}

TEST(nvn_marks_the_check_finds_a_write_that_sets_no_mark_and_passes_those_that_do)
{
    uint64_t at = marks_setup_as(true), hp = hos.vm.host_page;
    CHECK(at != 0);
    uint64_t f0 = marks_faults();
    CHECK(unmarked_write(at + 2 * hp + 1, 7));
    CHECK_EQ(marks_faults(), f0 + 1);
    check_settle();
    CHECK_EQ(check_count(1), 1u);
    CHECK_EQ(check_count(0), 1u);
    /* the observer's fault dirtied the page, so the capture still took it */
    CHECK(!t_write(at + 3 * hp + 1, 7).faulted);
    check_settle();
    CHECK_EQ(check_count(1), 1u);
    CHECK_EQ(check_count(0), 2u);
    nvn_track_check_force(-1);
    nvn_track_remove(at, 32 * hp);
}

TEST(nvn_marks_the_layers_writers_pass_the_check)
{
    nvn_capture_force(1);
    uint64_t at = marks_setup_as(true), hp = hos.vm.host_page;
    CHECK(at != 0);
    uint8_t *m = hos.vm.base, w[32];
    memset(w, 0x3c, sizeof w);
    bool was = nvn_watch_internal(true);
    nvn_st8(nvn_guest(m), at + 1 * hp, 1);
    nvn_st16(nvn_guest(m), at + 2 * hp + 2, 2);
    nvn_st32(nvn_guest(m), at + 3 * hp + 4, 3);
    nvn_st64(nvn_guest(m), at + 4 * hp + 8, 4);
    memcpy(m + at + 5 * hp, w, sizeof w);
    nvn_wrote(nvn_guest(m), at + 5 * hp, sizeof w);
    /* replay writes, off (a plain copy) and on (put into the captures, the one writer that sets no mark) */
    nvn_replay_writes_force(0);
    nvn_replay_write(NVN_RW_COPY, nvn_guest(m), at + 6 * hp, w, sizeof w);
    nvn_replay_fill32(NVN_RW_FILL, nvn_guest(m), at + 7 * hp, 0x01020304u, 16);
    nvn_replay_writes_force(1);
    uint64_t before[8], after[8];
    nvn_replay_write_stats(before);
    nvn_replay_write(NVN_RW_COPY, nvn_guest(m + 1), at + 8 * hp - 1, w, sizeof w);
    nvn_replay_write_stats(after);
    CHECK_EQ(after[0], before[0] + 1);
    CHECK(!memcmp(m + at + 8 * hp, w, sizeof w));
    nvn_replay_writes_force(-1);
    nvn_watch_internal(was);
    check_settle();
    CHECK(check_count(0) >= 7u);
    CHECK_EQ(check_count(1), 0u);
    nvn_track_check_force(-1);
    nvn_track_remove(at, 32 * hp);
    nvn_capture_force(0);
}

/** @brief Makes a guest thread whose stack starts at top (not started: its stores are the test's). */
static bool make_thread(uint64_t top)
{
    uint32_t h = 0;
    return hos_create_thread(&h, 0x1000, 0, top, 44, -2, 0) == KR_SUCCESS;
}

/**
 * Lifted code sets no mark for a store near the stack pointer, so a page of a range tracked by marks that lies near a
 * guest thread's stack stays on write faults: a store there that sets no mark (as a stack store) is still taken.
 */
TEST(nvn_marks_pages_near_a_thread_stack_made_before_stay_on_faults)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x40000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    CHECK(make_thread(at + 8 * hp));
    uint64_t s0 = nvn_track_stack_pages();
    CHECK(nvn_track_add_marks(at, 32 * hp));
    CHECK(nvn_track_stack_pages() - s0 >= 8u);
    collect_pages();
    uint64_t f0 = marks_faults();
    CHECK(unmarked_write(at + 4 * hp + 8, 5));
    CHECK_EQ(marks_faults(), f0 + 1);
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(seen_lo, at + 4 * hp);
    nvn_track_remove(at, 32 * hp);
}

typedef struct {
    uint64_t at;
    int done;
} add_while_mapping;

static void *add_marks_while_mapping(void *arg)
{
    add_while_mapping *a = arg;
    bool ok = nvn_track_add_marks(a->at, hos.vm.host_page);
    __atomic_store_n(&a->done, ok ? 1 : -1, __ATOMIC_RELEASE);
    return NULL;
}

/** The mapper holds hos.lock and can be waiting for the mirror lock held at a marks add. */
TEST(nvn_marks_add_does_not_wait_for_the_kernel_during_a_map_change)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at);
    add_while_mapping a = { .at = at + 40 * hp };
    pthread_t th;
    hos_lock();
    int rc = pthread_create(&th, NULL, add_marks_while_mapping, &a);
    for (int i = 0; !rc && !__atomic_load_n(&a.done, __ATOMIC_ACQUIRE) && i < 500; ++i) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    int done = __atomic_load_n(&a.done, __ATOMIC_ACQUIRE);
    hos_unlock();
    CHECK_EQ(rc, 0);
    CHECK_EQ(pthread_join(th, NULL), 0);
    CHECK_EQ(done, 1);
    collect_pages();
    uint64_t f0 = marks_faults();
    CHECK(unmarked_write(a.at + 8, 5));
    CHECK_EQ(marks_faults(), f0 + 1);
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(seen_lo, a.at);
    nvn_track_remove(a.at, hp);
    nvn_track_remove(at, 32 * hp);
}

/** A thread made over pages already tracked by marks moves those near its stack to faults before it can run. */
TEST(nvn_marks_a_thread_made_over_tracked_pages_moves_them_to_faults)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    /* first not near any stack: a store that sets no mark is not seen (what the guard is for) */
    CHECK(unmarked_write(at + 4 * hp + 8, 5));
    CHECK_EQ(collect_pages(), 0u);
    uint64_t s0 = nvn_track_stack_pages();
    CHECK(make_thread(at + 8 * hp));
    CHECK(nvn_track_stack_pages() - s0 >= 8u);
    /* the demoted pages are dirty once (their marks may have been missed), then armed by the collect */
    CHECK(collect_pages() >= 8u);
    uint64_t f0 = marks_faults();
    CHECK(unmarked_write(at + 4 * hp + 16, 6));
    CHECK_EQ(marks_faults(), f0 + 1);
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(seen_lo, at + 4 * hp);
    nvn_track_remove(at, 32 * hp);
}

/**
 * The console's svcCreateThread gives only a stack's top. A stack carved from a large heap block is known first as its
 * top 64 KiB, not the whole block: tracked pages far below stay on marks.
 */
TEST(nvn_marks_a_thread_stack_in_a_large_block_is_known_from_its_top)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    uint64_t s0 = nvn_track_stack_pages();
    CHECK(make_thread(at + 0x300000));
    CHECK_EQ(nvn_track_stack_pages(), s0);
    CHECK(unmarked_write(at + 4 * hp + 8, 5));
    CHECK_EQ(collect_pages(), 0u);
    nvn_track_remove(at, 32 * hp);
}

/**
 * When a thread's stack pointer goes just below the stack known for it, the known stack grows down past it; when it
 * goes far away in the same block (a stack the program made itself), memory around it becomes a stack, not the whole
 * block. Either way before any store through it, and tracked pages near the new stack move to write faults.
 */
TEST(nvn_marks_a_stack_pointer_below_the_known_stack_grows_it_first)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    hos_thread *t = hos_current();
    rl_ctx *c = t ? t->rt->ctx : NULL;
    CHECK(c != NULL);
    if (!c)
        return;
    uint64_t top0 = t->stack_top, slo0 = t->stack_lo, lo0 = c->stack_lo, hi0 = c->stack_hi, top = at + 0x300000;
    t->stack_top = top;
    t->stack_lo = 0;
    c->stack_lo = top - 0x10000;
    c->stack_hi = top;
    uint64_t s0 = nvn_track_stack_pages();
    CHECK_EQ(rl_sp_set(c, top - 0x8000), top - 0x8000);
    CHECK_EQ(nvn_track_stack_pages(), s0);
    CHECK_EQ(rl_sp_set(c, top - 0x18000), top - 0x18000);
    CHECK(c->stack_lo <= top - 0x18000 && c->stack_lo >= top - 0x40000 && c->stack_hi == top);
    CHECK_EQ(nvn_track_stack_pages(), s0);
    CHECK_EQ(rl_sp_set(c, at + 8 * hp), at + 8 * hp);
    CHECK(nvn_track_stack_pages() - s0 >= 8u);
    CHECK(c->stack_lo <= at + 8 * hp && c->stack_hi >= at + 8 * hp);
    CHECK(c->stack_hi - c->stack_lo <= 0x22000u);
    /* back on the thread's own stack: known, nothing asked of the hook */
    uint64_t s1 = nvn_track_stack_pages();
    CHECK_EQ(rl_sp_set(c, top - 0x100), top - 0x100);
    CHECK_EQ(nvn_track_stack_pages(), s1);
    CHECK_EQ(c->stack_hi, top);
    CHECK_EQ(rl_sp_set(c, at + 8 * hp), at + 8 * hp);
    CHECK(collect_pages() >= 8u);
    uint64_t f0 = marks_faults();
    CHECK(unmarked_write(at + 4 * hp + 16, 6));
    CHECK_EQ(marks_faults(), f0 + 1);
    CHECK_EQ(collect_pages(), 1u);
    t->stack_top = top0;
    t->stack_lo = slo0;
    c->stack_lo = lo0;
    c->stack_hi = hi0;
    nvn_track_remove(at, 32 * hp);
}

/**
 * A program can run on a stack no thread was made with (it sets the stack pointer itself). Lifted code tells the
 * runtime when the stack pointer leaves the memory known as the thread's stack (rl_sp_set), before any store through
 * it, and tracked pages near the new stack move to write faults as for a thread's own.
 */
TEST(nvn_marks_a_stack_pointer_moved_into_tracked_pages_moves_them_to_faults)
{
    uint64_t at = marks_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    rl_ctx *c = hos_current() ? hos_current()->rt->ctx : NULL;
    CHECK(c != NULL);
    if (!c)
        return;
    CHECK(unmarked_write(at + 4 * hp + 8, 5));
    CHECK_EQ(collect_pages(), 0u);
    uint64_t s0 = nvn_track_stack_pages(), lo0 = c->stack_lo, hi0 = c->stack_hi;
    CHECK_EQ(rl_sp_set(c, at + 8 * hp), at + 8 * hp);
    CHECK(nvn_track_stack_pages() - s0 >= 8u);
    CHECK(c->stack_lo <= at + 8 * hp && c->stack_hi >= at + 8 * hp);
    CHECK(collect_pages() >= 8u);
    uint64_t f0 = marks_faults();
    CHECK(unmarked_write(at + 4 * hp + 16, 6));
    CHECK_EQ(marks_faults(), f0 + 1);
    CHECK_EQ(collect_pages(), 1u);
    CHECK_EQ(seen_lo, at + 4 * hp);
    /* inside the memory now known, nothing is asked again */
    uint64_t s1 = nvn_track_stack_pages();
    (void)rl_sp_set(c, at + 6 * hp);
    CHECK_EQ(nvn_track_stack_pages(), s1);
    c->stack_lo = lo0;
    c->stack_hi = hi0;
    nvn_track_remove(at, 32 * hp);
}

/**
 * A range imported into the host device as host memory (nvn_watch_import) is never write protected for its watches:
 * amdgpu refuses a submission when a page of a userptr buffer object is read-only. Its watches learn CPU writes from
 * write marks, taken before they answer.
 */
static uint64_t import_setup(void)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
    uint64_t at = (heap + 0x80000 + 16 * hp - 1) / (16 * hp) * (16 * hp);
    if (!rl_dirty_on(&hos.vm))
        return 0;
    nvn_watch_import(at, 32 * hp, true);
    return at;
}

static uint64_t import_hits(int layer)
{
    uint64_t n[3];
    nvn_watch_import_counts(n);
    return n[1 + layer];
}

TEST(nvn_import_watches_over_imported_pages_leave_them_writable)
{
    uint64_t at = import_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    nvn_watch a, e;
    CHECK(nvn_watch_start(&a, at + 2 * hp, 3 * hp));
    CHECK(nvn_watch_start_exact(&e, at + 8 * hp, hp));
    uint64_t f0 = marks_faults();
    CHECK(unmarked_write(at + 2 * hp + 1, 1));
    CHECK(unmarked_write(at + 8 * hp + 1, 1));
    CHECK_EQ(marks_faults(), f0);
    nvn_watch_import(at, 32 * hp, false);
}

TEST(nvn_import_a_live_prompt_refreshes_the_watched_texture)
{
    uint64_t at = import_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    nvn_watch icon, adjacent;
    CHECK(nvn_watch_start(&icon, at + 2 * hp, hp));
    CHECK(nvn_watch_start(&adjacent, at + 6 * hp, hp));
    const uint8_t bytes[] = { 0xab, 0xcd };
    rl_prompts_seg seg = { at + 2 * hp + 16, sizeof bytes, bytes };
    nvn_prompts_write(NULL, &seg, 1);
    CHECK(!memcmp(hos.vm.base + seg.addr, bytes, sizeof bytes));
    CHECK(nvn_watch_changed(&icon));
    CHECK(!nvn_watch_changed(&adjacent));
    nvn_watch_import(at, 32 * hp, false);
}

TEST(nvn_import_a_runtime_write_into_a_watched_imported_page_is_seen)
{
    uint64_t at = import_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    nvn_watch a, b;
    CHECK(nvn_watch_start(&a, at + 2 * hp, 2 * hp));
    CHECK(nvn_watch_start(&b, at + 6 * hp, 2 * hp));
    CHECK(!nvn_watch_changed(&a));
    CHECK(!nvn_watch_changed(&b));
    /* a service writing for the guest (an fs read into a game buffer, svc copies): rl_vm_kernel_write marks */
    uint8_t buf[40];
    memset(buf, 0x5a, sizeof buf);
    uint64_t h0 = import_hits(0);
    rl_vm_kernel_write(&hos.vm, at + 3 * hp + 100, buf, sizeof buf);
    CHECK(nvn_watch_changed(&a));
    CHECK(nvn_watch_cpu_changed(&a));
    CHECK(!nvn_watch_changed(&b));
    CHECK_EQ(import_hits(0), h0 + 1);
    nvn_watch_import(at, 32 * hp, false);
}

TEST(nvn_import_a_guest_store_is_seen_by_an_exact_watch_and_a_layer_write_is_no_cpu_write)
{
    uint64_t at = import_setup(), hp = hos.vm.host_page, p = at + 10 * hp;
    CHECK(at != 0);
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, p, hp));
    uint64_t since = nvn_watch_now();
    /* the layer writes the page (a GPU result put back): changed, but no guest CPU write */
    bool was = nvn_watch_internal(true);
    nvn_st32(nvn_guest(hos.vm.base), p + 16, 7);
    nvn_watch_internal(was);
    CHECK(!nvn_watch_cpu_after(p, hp, since));
    CHECK(nvn_watch_changed(&w));
    /* armed again, then a lifted store: a CPU write after it, whatever bytes of the page are asked about */
    CHECK(nvn_watch_start_exact(&w, p, hp));
    since = nvn_watch_now();
    uint32_t v = 9;
    guest_store(p + 2048, &v, 4);
    CHECK(nvn_watch_cpu_after(p + 8, 8, since));
    CHECK(nvn_watch_cpu_changed(&w));
    nvn_watch_import(at, 32 * hp, false);
}

#if defined(RL_CHECKS)
static void check_cpu_group_skip(bool imported)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x800000), hp = hos.vm.host_page, group = hp * 64;
    uint64_t at = (heap + group - 1) / group * group;
    CHECK(at + 2 * group <= heap + 0x800000);
    CHECK(rl_dirty_on(&hos.vm));
    CHECK(nvn_track_add_marks(at, 2 * group));
    collect_pages();
    uint64_t dirty = at + group;
    if (imported)
        nvn_watch_import(dirty, hp, true);
    nvn_watch w;
    CHECK(nvn_watch_start_exact(&w, dirty, hp));
    uint64_t since = nvn_watch_now(), visited;
    uint64_t faults = marks_faults();
    CHECK(!t_write(dirty + 24, 5).faulted);
    CHECK_EQ(marks_faults(), faults + !imported);
    CHECK(nvn_watch_cpu_after_visits(at + 1, group + 24, since, &visited));
    CHECK_EQ(visited, 1u);
    CHECK(!nvn_watch_cpu_after_visits(at + 1, group - 1, since, &visited));
    CHECK_EQ(visited, 0u);
    CHECK_EQ(nvn_watch_cpu_after(dirty, 24, since), imported);
    CHECK(nvn_watch_cpu_after(dirty + 24, 1, since));
    CHECK(!nvn_watch_cpu_after(dirty + hp, 1, since));
    if (imported)
        nvn_watch_import(dirty, hp, false);
    nvn_track_remove(at, 2 * group);
}

TEST(nvn_marks_cpu_scan_skips_clean_allocated_group_before_fault)
{
    check_cpu_group_skip(false);
}

TEST(nvn_marks_cpu_scan_skips_clean_allocated_group_before_import)
{
    check_cpu_group_skip(true);
}
#endif

TEST(nvn_import_marks_set_before_a_watch_starts_are_not_a_change_after_it)
{
    uint64_t at = import_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    uint32_t v = 3;
    guest_store(at + 12 * hp + 4, &v, 4);
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at + 12 * hp, hp));
    CHECK(!nvn_watch_changed(&w));
    CHECK(!nvn_watch_cpu_changed(&w));
    nvn_watch_import(at, 32 * hp, false);
}

/*
 * A watch's collection of imported pages' marks (nvn_watch_stamp at each draw's texture sync) runs once after each
 * guest synchronization point the replay passes (nvn_watch_guest_sync), not at every call: between two such points the
 * replay cannot be required to see a guest write (on the console it is a race). A store followed by a sync is seen
 * by the next stamp.
 */
TEST(nvn_import_a_watch_collection_runs_once_per_guest_sync)
{
    uint64_t at = import_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    nvn_watch w;
    CHECK(nvn_watch_start(&w, at + 4 * hp, hp));
    nvn_watch_guest_sync();
    uint64_t h0 = nvn_watch_sync_harvests();
    nvn_watch_stamp();
    CHECK_EQ(nvn_watch_sync_harvests(), h0 + 1);
    for (int i = 0; i < 100; i++)
        nvn_watch_stamp();
    CHECK_EQ(nvn_watch_sync_harvests(), h0 + 1);
    uint32_t v = 5;
    guest_store(at + 4 * hp + 8, &v, 4);
    nvn_watch_guest_sync();
    uint64_t s0 = nvn_watch_stamp();
    CHECK_EQ(nvn_watch_sync_harvests(), h0 + 2);
    CHECK(nvn_watch_changed(&w));
    CHECK(s0 != 0);
    nvn_watch_import(at, 32 * hp, false);
}

TEST(nvn_import_an_armed_page_whose_import_goes_is_write_protected_again)
{
    uint64_t at = import_setup(), hp = hos.vm.host_page, p = at + 14 * hp;
    CHECK(at != 0);
    nvn_watch w;
    CHECK(nvn_watch_start(&w, p, hp));
    nvn_watch_import(at, 32 * hp, false);
    uint64_t f0 = marks_faults();
    CHECK(!nvn_watch_changed(&w));
    CHECK(unmarked_write(p + 3, 1));
    CHECK_EQ(marks_faults(), f0 + 1);
    CHECK(nvn_watch_changed(&w));
}

TEST(nvn_import_a_heap_pool_is_safe_and_one_over_a_thread_stack_is_reported)
{
    uint64_t u0 = nvn_watch_import_unsafe();
    uint64_t at = import_setup(), hp = hos.vm.host_page;
    CHECK(at != 0);
    CHECK_EQ(nvn_watch_import_unsafe(), u0);
    /* a thread whose stack lies inside the imported pages: lifted stack stores there set no mark */
    CHECK(make_thread(at + 20 * hp));
    CHECK(nvn_watch_import_unsafe() > u0);
    nvn_watch_import(at, 32 * hp, false);
}
