/**
 * @file test_native.c
 * @brief Native execution KATs: a small A64 program runs on the host CPU through the patch table relift-cpu-arm64
 * built for it (native_kat.h, kept current by that crate's tests). The guest program, assembled with GNU as:
 *
 *     _start: b main
 *             .word 0
 *     main:   movz x18, #0x5a5a; movk x18, #0x1234, lsl #16
 *             adr x0, s_hello; mov x1, #11; svc #0x27
 *             movz x9, #0x5a5a; movk x9, #0x1234, lsl #16; cmp x18, x9; b.ne fail
 *             mrs x2, tpidrro_el0; cbz x2, fail
 *             movz x3, #0xbeef; msr tpidr_el0, x3; mrs x4, tpidr_el0; cmp x4, x3; b.ne fail
 *             mrs x5, cntfrq_el0; movz x6, #0xf800; movk x6, #0x124, lsl #16; cmp x5, x6; b.ne fail
 *             mrs x7, cntpct_el0; mov x12, #0x100000
 *     spin:   subs x12, x12, #1; b.ne spin
 *             mrs x8, cntpct_el0; sub x13, x8, x7; adr x0, s_ticks; str x13, [x0]
 *             adr x0, s_still; cbz x13, still; adr x0, s_moved
 *     still:  mov x1, #10; svc #0x27
 *             mrs x10, ctr_el0; movz x11, #0xc004; movk x11, #0x8444, lsl #16; cmp x10, x11; b.ne fail
 *             mrs x14, fpcr; orr x15, x14, #0x1000000; msr fpcr, x15; mrs x16, fpcr; cmp x16, x15; b.ne fail
 *             msr fpcr, x14
 *             adr x0, s_pass; mov x1, #11; svc #0x27; b out
 *     fail:   adr x0, s_fail; mov x1, #11; svc #0x27
 *     out:    svc #0x07; b out
 *
 * with "INFO native", "PASS native", "FAIL native", "INFO still" and "INFO moved" on the rodata page (0x1000) and
 * s_ticks on the data page (0x2000).
 */
#include "loader.h"
#include "t.h"

#include <relift/arm64/native.h>

#include <limits.h>
#include <pthread.h>
#include <ftw.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "hos.h"
#include "native_kat.h"
#include "nvn/nvn_priv.h"

#define BASE 0x8000000ull
#define ORIGIN 0x1000000000ull

static const rl_switch_module g_module = {
    .name = "main",
    .base = BASE,
    .image = kat_image,
    .image_size = sizeof kat_image,
    .text_off = 0,
    .text_size = 0x1000,
    .ro_off = 0x1000,
    .ro_size = 0x1000,
    .data_off = 0x2000,
    .data_size = 0x1000,
    .bss_size = 0,
};

static const rl_switch_program g_program = {
    .modules = &g_module,
    .module_count = 1,
    .entry = BASE,
    .address_space_type = 3,
    .main_prio = 44,
    .main_core = 0,
    .main_stack_size = 0x100000,
    .program_id = 0x0100000000012346ull,
};

static const rl_switch_module g_spin_module = {
    .name = "main",
    .base = BASE,
    .image = spin_image,
    .image_size = sizeof spin_image,
    .text_off = 0,
    .text_size = 0x1000,
    .ro_off = 0x1000,
    .ro_size = 0x1000,
    .data_off = 0x2000,
    .data_size = 0x1000,
    .bss_size = 0x4000,
};

static const rl_switch_program g_spin_program = {
    .modules = &g_spin_module,
    .module_count = 1,
    .entry = BASE,
    .address_space_type = 3,
    .main_prio = 44,
    .main_core = 0,
    .main_stack_size = 0x100000,
    .program_id = 0x0100000000012347ull,
};

static const rl_switch_module g_stray_module = {
    .name = "main",
    .base = BASE,
    .image = stray_image,
    .image_size = sizeof stray_image,
    .text_off = 0,
    .text_size = 0x1000,
    .ro_off = 0x1000,
    .ro_size = 0x1000,
    .data_off = 0x2000,
    .data_size = 0x1000,
    .bss_size = 0,
};

static const rl_switch_program g_stray_program = {
    .modules = &g_stray_module,
    .module_count = 1,
    .entry = BASE,
    .address_space_type = 3,
    .main_prio = 44,
    .main_core = 0,
    .main_stack_size = 0x100000,
    .program_id = 0x0100000000012348ull,
};

static const rl_switch_module g_wf_module = {
    .name = "main",
    .base = BASE,
    .image = wf_image,
    .image_size = sizeof wf_image,
    .text_off = 0,
    .text_size = 0x1000,
    .ro_off = 0x1000,
    .ro_size = 0x1000,
    .data_off = 0x2000,
    .data_size = 0x1000,
    .bss_size = 0x1000,
};

static const rl_switch_program g_wf_program = {
    .modules = &g_wf_module,
    .module_count = 1,
    .entry = BASE,
    .address_space_type = 3,
    .main_prio = 44,
    .main_core = 0,
    .main_stack_size = 0x100000,
    .program_id = 0x0100000000012349ull,
};

static const rl_switch_module g_wfbad_module = {
    .name = "main",
    .base = BASE,
    .image = wfbad_image,
    .image_size = sizeof wfbad_image,
    .text_off = 0,
    .text_size = 0x1000,
    .ro_off = 0x1000,
    .ro_size = 0x1000,
    .data_off = 0x2000,
    .data_size = 0x1000,
    .bss_size = 0x1000,
};

static const rl_switch_program g_wfbad_program = {
    .modules = &g_wfbad_module,
    .module_count = 1,
    .entry = BASE,
    .address_space_type = 3,
    .main_prio = 44,
    .main_core = 0,
    .main_stack_size = 0x100000,
    .program_id = 0x010000000001234aull,
};

/*
 * The data page (0x2000) as a write-stamped page: the guest's first store to it takes a host write fault. The hook runs
 * in the forked child only (a parent registration would stay for every later test). A watcher thread waits until
 * rl_wstamp_arm reports a stamp, which only a fault on that page can make, prints it, then sets the flag the guest waits
 * for at 0x2008; a guest whose store never faulted waits until the child's alarm.
 */
#define WF_PAGE (ORIGIN + BASE + 0x2000)
static rl_wstamp *g_wf;
static const rl_switch_hook *g_run_hook;
static void *wf_watch(void *arg)
{
    (void)arg;
    uint64_t stamp;
    /* The loader maps the module after start() and resets the page's protection: arm again once it is mapped. */
    usleep(300000);
    rl_wstamp_free(g_wf);
    g_wf = rl_wstamp_new(&hos.vm, WF_PAGE, 0x1000);
    if (!g_wf)
        return NULL;
    rl_wstamp_arm(g_wf, WF_PAGE, 0x1000);
    *(volatile uint64_t *)(uintptr_t)(WF_PAGE + 0x1000) = 1; /* armed: the guest may store */
    while ((stamp = rl_wstamp_arm(g_wf, WF_PAGE, 0x1000)) == 0)
        usleep(100);
    printf("INFO stamp %llu\n", (unsigned long long)stamp);
    fflush(NULL);
    *(volatile uint64_t *)(uintptr_t)(WF_PAGE + 0x1008) = 1;
    return NULL;
}
static int wf_start(void *user, uint64_t *code_free)
{
    (void)user;
    (void)code_free;
    g_wf = rl_wstamp_new(&hos.vm, WF_PAGE, 0x1000);
    if (!g_wf)
        return -1;
    rl_wstamp_arm(g_wf, WF_PAGE, 0x1000);
    pthread_t th;
    if (pthread_create(&th, NULL, wf_watch, NULL) != 0)
        return -1;
    pthread_detach(th);
    return 0;
}
static const rl_switch_hook g_wf_hook = {.name = "wfault", .start = wf_start};

static const rl_arm64_native_hook *g_run_hooks;
static size_t g_run_nhooks;

static char g_base[PATH_MAX];

static int rm_cb(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static uint64_t frozen_clock(void) { return 123456789ull; }

/**
 * @brief Runs program p natively in a child (with the guest clock frozen when frozen) and kills it after limit
 * seconds; output in out.
 */
static int run_program_native(const rl_switch_program *p, const rl_switch_native_module *nat, bool frozen,
                              unsigned limit, char *out, size_t n, int *status)
{
    int fds[2];
    size_t used = 0;
    const char *tmp = getenv("TMPDIR");
    snprintf(g_base, sizeof g_base, "%s/relift-native-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(g_base) || pipe(fds) != 0)
        return -1;
    char sdmc[PATH_MAX + 8];
    snprintf(sdmc, sizeof sdmc, "%s/sdmc", g_base);
    setenv("RELIFT_SDMC", sdmc, 1);
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[1]);
        alarm(limit);
        if (g_run_hook && rl_switch_add_hook(g_run_hook) != 0)
            _exit(91);
        if (rl_switch_set_native(nat, 1, ORIGIN, g_run_hooks, (uint32_t)g_run_nhooks) != 0)
            _exit(90);
        if (frozen)
            rl_set_guest_clock(frozen_clock);
        _exit(rl_switch_main(p, 0, NULL));
    }
    close(fds[1]);
    for (;;) {
        ssize_t k = read(fds[0], out + used, n - 1 - used);
        if (k <= 0)
            break;
        used += (size_t)k;
    }
    out[used] = 0;
    close(fds[0]);
    waitpid(pid, status, 0);
    nftw(g_base, rm_cb, 8, FTW_DEPTH | FTW_PHYS);
    return 0;
}

static int run_native(bool frozen, char *out, size_t n, int *status)
{
    return run_program_native(&g_program, kat_native, frozen, 60, out, n, status);
}

TEST(native_execution_is_offered_exactly_on_arm64_linux_and_android_hosts)
{
#if defined(__aarch64__) && defined(__linux__)
    CHECK_EQ(rl_arm64_native_host(), 1);
#else
    CHECK_EQ(rl_arm64_native_host(), 0);
    CHECK_EQ(rl_switch_set_native(kat_native, 1, ORIGIN, NULL, 0), -1);
#endif
}

TEST(native_kat_svc_tpidr_counters_ctr_fpcr_and_x18_across_a_trap)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    CHECK_EQ(run_native(false, out, sizeof out, &status), 0);
    CHECK(WIFEXITED(status));
    if (!WIFEXITED(status) || WEXITSTATUS(status))
        t_note("%s", out);
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK(strstr(out, "runs natively at 0x1008000000") != NULL);
    CHECK(strstr(out, "INFO native") != NULL);
    CHECK(strstr(out, "INFO moved") != NULL);
    CHECK(strstr(out, "PASS native") != NULL);
    CHECK(strstr(out, "FAIL native") == NULL);
}

TEST(native_code_runs_from_file_pages_and_no_guest_page_is_writable_and_executable)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    CHECK_EQ(run_native(false, out, sizeof out, &status), 0);
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK(strstr(out, "module main: native text and island mapped from") != NULL);
    CHECK(strstr(out, "executable guest mappings: 0 writable, 0 anonymous") != NULL);
    CHECK(strstr(out, "PASS native") != NULL);
}

/** @brief Offset in the file that backs host address a, and that file's path; false when a is not file backed. */
static bool file_offset_of(const void *a, char *path, size_t n, unsigned long long *off)
{
    FILE *f = fopen("/proc/self/maps", "re");
    char line[1024];
    bool ok = false;
    while (f && !ok && fgets(line, sizeof line, f)) {
        unsigned long lo, hi;
        unsigned long long o;
        int at = 0;
        char perm[8];
        if (sscanf(line, "%lx-%lx %7s %llx %*s %*u %n", &lo, &hi, perm, &o, &at) >= 4 && (uintptr_t)a >= lo &&
            (uintptr_t)a < hi && line[at] == '/') {
            line[strcspn(line, "\n")] = 0;
            snprintf(path, n, "%s", line + at);
            *off = o + ((uintptr_t)a - lo);
            ok = true;
        }
    }
    if (f)
        fclose(f);
    return ok;
}

TEST(native_code_maps_name_the_library_file_and_offset_the_guest_text_came_from)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    char path[512], want[1024];
    unsigned long long off = 0, ioff = 0;
    CHECK(file_offset_of(kat_native->text, path, sizeof path, &off));
    CHECK(file_offset_of(kat_native->island, path, sizeof path, &ioff));
    CHECK_EQ(run_native(false, out, sizeof out, &status), 0);
    CHECK_EQ(WEXITSTATUS(status), 0);
    /* One line per executable guest mapping: guest range, permissions, file offset and the file. */
    snprintf(want, sizeof want, "executable guest mapping 0x%llx-0x%llx r-xp offset 0x%llx %s",
             (unsigned long long)ORIGIN + BASE, (unsigned long long)ORIGIN + BASE + 0x1000, off, path);
    if (!strstr(out, want))
        t_note("want: %s\n%s\n", want, out);
    CHECK(strstr(out, want) != NULL);
    snprintf(want, sizeof want, "executable guest mapping 0x%llx-0x%llx r-xp offset 0x%llx %s",
             (unsigned long long)ORIGIN + BASE + 0x4000, (unsigned long long)ORIGIN + BASE + 0x8000, ioff, path);
    CHECK(strstr(out, want) != NULL);
    CHECK(strstr(out, "executable guest mappings: 0 writable, 0 anonymous") != NULL);
}

TEST(native_counter_reads_follow_the_guest_clock_so_a_stopped_clock_shows_no_tick)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    CHECK_EQ(run_native(true, out, sizeof out, &status), 0);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK(strstr(out, "INFO still") != NULL);
    CHECK(strstr(out, "PASS native") != NULL);
}

TEST(native_code_spinning_without_a_system_call_gives_its_core_to_a_woken_thread_of_higher_priority)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    CHECK_EQ(run_program_native(&g_spin_program, spin_native, false, 20, out, sizeof out, &status), 0);
    if (!strstr(out, "PASS spin"))
        t_note("%s\n", out);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK(strstr(out, "PASS spin") != NULL);
    CHECK(strstr(out, "FAIL spin") == NULL);
}

TEST(a_host_system_call_from_guest_code_stops_the_program_naming_its_address)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    CHECK_EQ(run_program_native(&g_stray_program, stray_native, false, 20, out, sizeof out, &status), 0);
    CHECK(strstr(out, "PASS stray!") == NULL);
    CHECK(strstr(out, "host system call 172 from guest code at 0x100800000c") != NULL);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) != 0);
}

TEST(native_x18_survives_a_write_fault_on_a_write_stamped_page_and_a_wrong_expectation_is_caught)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    g_run_hook = &g_wf_hook; /* added in each child, never in this process */
    CHECK_EQ(run_program_native(&g_wf_program, wf_native, false, 20, out, sizeof out, &status), 0);
    if (!strstr(out, "PASS wfault"))
        t_note("%s\n", out);
    CHECK(strstr(out, "PASS wfault") != NULL);
    CHECK(strstr(out, "FAIL wfault") == NULL);
    CHECK(strstr(out, "INFO stamp ") != NULL); /* the guest's store took a write fault the tracker stamped */
    /* Negative control: the same run with a wrong expected x18 in the guest must report FAIL. */
    CHECK_EQ(run_program_native(&g_wfbad_program, wfbad_native, false, 20, out, sizeof out, &status), 0);
    CHECK(strstr(out, "FAIL wfault") != NULL);
    CHECK(strstr(out, "PASS wfault") == NULL);
    CHECK(strstr(out, "INFO stamp ") != NULL);
    g_run_hook = NULL;
}

/* rtld treats CodeStatic regions as module headers. Query from the guest's patched entry: the loader has
 * finished mapping its island and slots, and the guest cannot exit before the queries have completed. */
static uint64_t qm_entry(rl_ctx *c, uint8_t *mem, void *user)
{
    (void)c;
    (void)mem;
    (void)user;
    const uint64_t info = ORIGIN + BASE + 0x2fc0;
    const uint64_t island = ORIGIN + BASE + hooke_native[0].island_off;
    uint32_t page = 0, ti = 0, ts = 0;
    if (hos_query_memory(info, island, &page) == 0)
        memcpy(&ti, (const void *)(uintptr_t)(info + 0x10), sizeof ti);
    if (hos_query_memory(info, island + hooke_native[0].island_code_size, &page) == 0)
        memcpy(&ts, (const void *)(uintptr_t)(info + 0x10), sizeof ts);
    printf("INFO qm island %#x slots %#x\n", ti, ts);
    fflush(stdout);
    return 0;
}

TEST(svc_query_memory_reports_neither_native_island_nor_slots_as_code)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    rl_switch_module m = g_module;
    m.image = hooke_image;
    m.image_size = sizeof hooke_image;
    rl_switch_program p = g_program;
    p.modules = &m;
    const rl_arm64_native_hook hook = {qm_entry, NULL, 0};
    g_run_hooks = &hook;
    g_run_nhooks = 1;
    int rc = run_program_native(&p, hooke_native, false, 60, out, sizeof out, &status);
    g_run_hooks = NULL;
    g_run_nhooks = 0;
    CHECK_EQ(rc, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    unsigned ti = 0, ts = 0;
    const char *at = strstr(out, "INFO qm island ");
    CHECK(at != NULL);
    if (!at)
        return;
    CHECK_EQ(sscanf(at, "INFO qm island %x slots %x", &ti, &ts), 2);
    CHECK_EQ(ti, MS_INACCESSIBLE);
    CHECK_EQ(ts, MS_INACCESSIBLE);
}

/* The build registers link-time addresses before the loader chooses the native origin. The SDK
 * installs a live function pointer at the moved word; only the address of the word needs rebasing. */
static uint64_t nvn_layout_entry(rl_ctx *c, uint8_t *mem, void *user)
{
    (void)c;
    (void)user;
    const struct rl_nvn_driver *drv = nvn_driver_record();
    const uint64_t target = ORIGIN + BASE + 0x84;
    memcpy(mem + ORIGIN + BASE + 0x2100, &target, sizeof target);
    if (drv && drv->layout && drv->layout->settings_hook == ORIGIN + BASE + 0x2100 &&
        rl_ld64(mem, drv->layout->settings_hook) == target && drv->layout->storage_class == ORIGIN + BASE + 0x80)
        puts("PASS native NVN layout");
    else if (drv && drv->layout)
        printf("FAIL NVN settings word %#llx storage %#llx\n", (unsigned long long)drv->layout->settings_hook,
               (unsigned long long)drv->layout->storage_class);
    fflush(stdout);
    return 0;
}

TEST(native_nvn_layout_finds_the_sdk_settings_word_and_storage_function)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static const struct rl_nvn_layout layout = {.settings_hook = BASE + 0x2100, .storage_class = BASE + 0x80};
    static const struct rl_nvn_driver driver = {.generation = 2, .layout = &layout};
    static char out[1 << 16];
    rl_switch_module m = g_module;
    m.image = hooke_image;
    m.image_size = sizeof hooke_image;
    rl_switch_program p = g_program;
    p.modules = &m;
    const rl_arm64_native_hook hook = {nvn_layout_entry, NULL, 0};
    rl_nvn_set_driver(&driver);
    g_run_hook = rl_nvn_switch_hook();
    g_run_hooks = &hook;
    g_run_nhooks = 1;
    int status = 0;
    int rc = run_program_native(&p, hooke_native, false, 60, out, sizeof out, &status);
    g_run_hook = NULL;
    g_run_hooks = NULL;
    g_run_nhooks = 0;
    rl_nvn_set_driver(NULL);
    CHECK_EQ(rc, 0);
    if (!strstr(out, "PASS native NVN layout"))
        t_note("%s", out);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(strstr(out, "PASS native NVN layout") != NULL);
}

/* Native callers follow the address rtld reads from dynsym, not the lifted dispatch table. */
static uint64_t native_export(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->x[0] += 17;
    return c->x[30];
}

static rl_fn native_replace(void *user, const char *name)
{
    (void)user;
    return !strcmp(name, "native_export") ? native_export : NULL;
}

static uint64_t check_export(rl_ctx *c, uint8_t *mem, void *user)
{
    (void)user;
    uint64_t value;
    memcpy(&value, mem + ORIGIN + BASE + 0x1120, 8);
    if (value != 0x100) {
        rl_ctx nested = *c;
        nested.pc = ORIGIN + BASE + value;
        nested.entry_set = 1;
        nested.x[30] = nested.entry_ra = 0x1234;
        nested.x[0] = 25;
        if (rl_arm64_native_enter(&nested, mem) == 0x1234 && nested.x[0] == 42)
            puts("PASS native export");
    } else {
        puts("FAIL rtld still sees raw export");
    }
    fflush(stdout);
    return 0;
}

TEST(native_rtld_export_calls_host_override)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    static uint8_t image[sizeof hooke_image];
    memcpy(image, hooke_image, sizeof image);
    const uint32_t mod = 0x1500, delta = 0x100;
    memcpy(image + 4, &mod, 4);
    memcpy(image + mod, "MOD0", 4);
    memcpy(image + mod + 4, &delta, 4);
    const uint64_t dyn[] = {5, 0x1200, 6, 0x1100, 10, 15, 4, 0x1400, 0, 0};
    memcpy(image + mod + delta, dyn, sizeof dyn);
    const uint64_t sym[] = {UINT64_C(0x1001200000001), 0x100, 4};
    memcpy(image + 0x1118, sym, sizeof sym);
    memcpy(image + 0x1200, "\0native_export", 15);
    const uint32_t count = 2;
    memcpy(image + 0x1404, &count, 4);
    rl_switch_module m = g_module;
    m.image = image;
    m.image_size = sizeof image;
    rl_switch_program p = g_program;
    p.modules = &m;
    static const rl_switch_hook exports = {.name = "exports", .replace = native_replace};
    const rl_arm64_native_hook hook = {check_export, NULL, 0};
    g_run_hook = &exports;
    g_run_hooks = &hook;
    g_run_nhooks = 1;
    int status = 0;
    int rc = run_program_native(&p, hooke_native, false, 60, out, sizeof out, &status);
    g_run_hook = NULL;
    g_run_hooks = NULL;
    g_run_nhooks = 0;
    CHECK_EQ(rc, 0);
    if (!strstr(out, "PASS native export"))
        t_note("%s", out);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(strstr(out, "PASS native export") != NULL);
}

#if defined(__aarch64__) && !defined(_WIN32) && !defined(__APPLE__)
/* host_regs_enter(c, mem, &result): loads distinct values into the host's callee-saved x19..x28 and d8..d15, calls
 * rl_arm64_native_enter(c, mem), stores its result and returns how many of those host registers changed. */
uint64_t host_regs_enter(rl_ctx *c, uint8_t *mem, uint64_t *result);
__asm__(".text\n.globl host_regs_enter\n.type host_regs_enter,%function\nhost_regs_enter:\n"
        "stp x29, x30, [sp, #-176]!\n"
        "stp x19, x20, [sp, #16]\nstp x21, x22, [sp, #32]\nstp x23, x24, [sp, #48]\nstp x25, x26, [sp, #64]\n"
        "stp x27, x28, [sp, #80]\nstp d8, d9, [sp, #96]\nstp d10, d11, [sp, #112]\nstp d12, d13, [sp, #128]\n"
        "stp d14, d15, [sp, #144]\nstr x2, [sp, #160]\n"
        "mov x19, #0x1013\nmov x20, #0x1014\nmov x21, #0x1015\nmov x22, #0x1016\nmov x23, #0x1017\n"
        "mov x24, #0x1018\nmov x25, #0x1019\nmov x26, #0x101a\nmov x27, #0x101b\nmov x28, #0x101c\n"
        "mov x9, #0x2008\nfmov d8, x9\nmov x9, #0x2009\nfmov d9, x9\nmov x9, #0x200a\nfmov d10, x9\n"
        "mov x9, #0x200b\nfmov d11, x9\nmov x9, #0x200c\nfmov d12, x9\nmov x9, #0x200d\nfmov d13, x9\n"
        "mov x9, #0x200e\nfmov d14, x9\nmov x9, #0x200f\nfmov d15, x9\n"
        "bl rl_arm64_native_enter\n"
        "ldr x2, [sp, #160]\nstr x0, [x2]\nmov x0, #0\n"
        "mov x3, #0x1013\ncmp x19, x3\ncinc x0, x0, ne\nmov x3, #0x1014\ncmp x20, x3\ncinc x0, x0, ne\n"
        "mov x3, #0x1015\ncmp x21, x3\ncinc x0, x0, ne\nmov x3, #0x1016\ncmp x22, x3\ncinc x0, x0, ne\n"
        "mov x3, #0x1017\ncmp x23, x3\ncinc x0, x0, ne\nmov x3, #0x1018\ncmp x24, x3\ncinc x0, x0, ne\n"
        "mov x3, #0x1019\ncmp x25, x3\ncinc x0, x0, ne\nmov x3, #0x101a\ncmp x26, x3\ncinc x0, x0, ne\n"
        "mov x3, #0x101b\ncmp x27, x3\ncinc x0, x0, ne\nmov x3, #0x101c\ncmp x28, x3\ncinc x0, x0, ne\n"
        "fmov x4, d8\nmov x3, #0x2008\ncmp x4, x3\ncinc x0, x0, ne\nfmov x4, d9\nmov x3, #0x2009\ncmp x4, x3\ncinc x0, x0, ne\n"
        "fmov x4, d10\nmov x3, #0x200a\ncmp x4, x3\ncinc x0, x0, ne\nfmov x4, d11\nmov x3, #0x200b\ncmp x4, x3\ncinc x0, x0, ne\n"
        "fmov x4, d12\nmov x3, #0x200c\ncmp x4, x3\ncinc x0, x0, ne\nfmov x4, d13\nmov x3, #0x200d\ncmp x4, x3\ncinc x0, x0, ne\n"
        "fmov x4, d14\nmov x3, #0x200e\ncmp x4, x3\ncinc x0, x0, ne\nfmov x4, d15\nmov x3, #0x200f\ncmp x4, x3\ncinc x0, x0, ne\n"
        "ldp x19, x20, [sp, #16]\nldp x21, x22, [sp, #32]\nldp x23, x24, [sp, #48]\nldp x25, x26, [sp, #64]\n"
        "ldp x27, x28, [sp, #80]\nldp d8, d9, [sp, #96]\nldp d10, d11, [sp, #112]\nldp d12, d13, [sp, #128]\n"
        "ldp d14, d15, [sp, #144]\nldp x29, x30, [sp], #176\nret\n");

/** @brief Calls the guest function at code offset off with the caller-saved registers full of the host's values, checks
 * what AAPCS64 promises (x19..x28, v8..v15 and sp as they were; x0 and v0 as the guest returned them), and says whether
 * the host's own callee-saved registers survived. */
static void clobber_one(rl_ctx *c, uint8_t *mem, uint32_t off, const char *tag, bool callee_clobbered)
{
    rl_ctx n = *c;
    n.pc = ORIGIN + BASE + off;
    n.entry_set = 1;
    for (int i = 0; i < 31; i++)
        if (i < 19 || i > 28)
            n.x[i] = 0x5151515151515151ull + (uint64_t)i;
    n.x[30] = n.entry_ra = 0x1234;
    for (int i = 19; i <= 28; i++)
        n.x[i] = 0x900dull + (uint64_t)i;
    for (int i = 0; i < 32; i++) {
        n.v[i].d[0] = 0xC0DE0000ull + (uint64_t)i;
        n.v[i].d[1] = 0xFACE0000ull + (uint64_t)i;
    }
    rl_ctx before = n;
    uint64_t r = 0;
    uint64_t host_changed = host_regs_enter(&n, mem, &r);
    int bad = 0;
    bad += r != 0x1234;
    bad += host_changed != 0;
    bad += n.x[0] != 0x77;
    if (!callee_clobbered)
        bad += n.v[0].d[0] != ~0ull || n.v[0].d[1] != ~0ull;
    bad += n.sp != before.sp;
    int callee = 0;
    for (int i = 19; i <= 28; i++)
        callee += n.x[i] != before.x[i];
    for (int i = 8; i < 16; i++)
        callee += n.v[i].d[0] != before.v[i].d[0] || n.v[i].d[1] != before.v[i].d[1];
    /* a well-behaved callee keeps them; the bad one broke x19 and the check must see it */
    bad += callee_clobbered ? callee == 0 : callee != 0;
    printf("%s clobber %s r=%#llx x0=%#llx host_changed=%llu callee_diffs=%d\n", bad ? "FAIL" : "PASS", tag,
           (unsigned long long)r, (unsigned long long)n.x[0], (unsigned long long)host_changed, callee);
    fflush(stdout);
}

static uint64_t clobber_hook(rl_ctx *c, uint8_t *mem, void *user)
{
    (void)user;
    clobber_one(c, mem, 0xA0, "good", false);
    clobber_one(c, mem, 0x180, "bad", true);
    return 0;
}

TEST(native_a_guest_that_clobbers_every_caller_saved_register_leaves_the_host_and_callee_saved_state_intact)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    rl_switch_module m = g_module;
    m.image = hooke_image;
    m.image_size = sizeof hooke_image;
    rl_switch_program p = g_program;
    p.modules = &m;
    const rl_arm64_native_hook hook = {clobber_hook, NULL, 0};
    g_run_hooks = &hook;
    g_run_nhooks = 1;
    int rc = run_program_native(&p, hooke_native, false, 60, out, sizeof out, &status);
    g_run_hooks = NULL;
    g_run_nhooks = 0;
    CHECK_EQ(rc, 0);
    if (!strstr(out, "PASS clobber bad"))
        t_note("%s", out);
    CHECK(strstr(out, "PASS clobber good") != NULL);
    CHECK(strstr(out, "PASS clobber bad") != NULL);
    CHECK(strstr(out, "FAIL clobber") == NULL);
}
#endif

TEST(native_entries_are_counted_per_target_and_caller)
{
    rl_arm64_native_note_entry(0x5000, 0x10);
    rl_arm64_native_note_entry(0x5000, 0x10);
    rl_arm64_native_note_entry(0x5000, 0x20);
    rl_arm64_native_note_entry(0x6000, 0x10);
    CHECK_EQ(rl_arm64_native_entry_hits(0x5000), 3);
    CHECK_EQ(rl_arm64_native_entry_hits(0x6000), 1);
    CHECK_EQ(rl_arm64_native_entry_hits(0x7000), 0);
}

static int known_dead(const void *v) { return v == (const void *)0x2000; }

TEST(native_tls_slot_is_claimed_only_when_free_ours_or_left_by_a_dead_native_thread)
{
    void *slot = NULL, *nt = (void *)0x1000;
    CHECK_EQ(rl_arm64_native_tls_claim(&slot, nt, known_dead), 0);
    CHECK(slot == nt);
    CHECK_EQ(rl_arm64_native_tls_claim(&slot, nt, known_dead), 0); /* again: its own */
    slot = (void *)0x2000; /* an earlier life of this thread pointer */
    CHECK_EQ(rl_arm64_native_tls_claim(&slot, nt, known_dead), 0);
    CHECK(slot == nt);
    slot = (void *)0x3000; /* another library's: left alone */
    CHECK_EQ(rl_arm64_native_tls_claim(&slot, nt, known_dead), -1);
    CHECK(slot == (void *)0x3000);
    CHECK_EQ(rl_arm64_native_tls_claim(&slot, nt, NULL), -1);
}

#if defined(__aarch64__) && !defined(_WIN32) && !defined(__APPLE__)
/* Stage 6: the Entry handler, driven through the trap entry with a synthetic site table (no guest image). */
uint64_t rl_arm64_native_trap_site(rl_ctx *c, uint64_t ret, void *nt);

static uint64_t hook_add(rl_ctx *c, uint8_t *mem, void *user)
{
    (void)mem;
    (*(int *)user)++;
    return c->x[0] + c->x[1];
}

TEST(native_entry_sites_run_the_host_call_table_in_both_modes_and_refuse_an_invalid_index)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    int calls = 0;
    rl_arm64_native_hook tab[2] = {{hook_add, &calls, 1}, {hook_add, &calls, 0}};
    CHECK_EQ(rl_arm64_native_set_hooks(tab, 2), 0);
    rl_arm64_native_site sites[3] = {
        {RL_NATIVE_ENTRY, 0, 0x100, 0x1000},
        {RL_NATIVE_ENTRY, 1, 0x200, 0x2000},
        {RL_NATIVE_ENTRY, 2, 0x300, 0x3000},
    };
    CHECK_EQ(rl_arm64_native_add_sites(sites, 3, 0), 0);
    static _Alignas(64) char nt[4096];
    static rl_ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = 5;
    c.x[1] = 6;
    CHECK_EQ(rl_arm64_native_trap_site(&c, 0x1000, nt), 0x1000); /* replacement: result in x0, back to the stub */
    CHECK_EQ(c.x[0], 11);
    CHECK_EQ(calls, 1);
    c.x[0] = 7;
    CHECK_EQ(rl_arm64_native_trap_site(&c, 0x2000, nt), 0x2000); /* entry hook: x0 left as it was */
    CHECK_EQ(c.x[0], 7);
    CHECK_EQ(calls, 2);
    pid_t pid = fork(); /* index 2 is past the table: fatal, the guest does not resume */
    if (pid == 0) {
        uint64_t r = rl_arm64_native_trap_site(&c, 0x3000, nt);
        _exit(r == 0 ? 42 : 43);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    CHECK(calls == 2);
    CHECK(WIFEXITED(st) ? WEXITSTATUS(st) != 43 : 1);
    CHECK_EQ(rl_arm64_native_set_hooks(NULL, 0), 0);
}
static uint64_t native_test_bank_call(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->x[30];
}

TEST(native_bank_calls_count_separately_from_patched_sites)
{
    static const rl_fn_entry entry = {.guest_addr = 0x200000, .fn = native_test_bank_call};
    static _Alignas(64) char nt[4096];
    static rl_ctx c;
    uint64_t before = rl_arm64_native_trap_count(RL_NATIVE_BANK);
    uint64_t exits = rl_arm64_native_trap_count(RL_NATIVE_EXIT);
    CHECK(rl_arm64_native_bank(entry.guest_addr, &entry, 1) != NULL);
    c.x[30] = 0x1234;
    CHECK_EQ(rl_arm64_native_trap_site(&c, entry.guest_addr + 4096, nt), entry.guest_addr + 0x300c);
    CHECK_EQ(c.pc, entry.guest_addr);
    CHECK_EQ(rl_arm64_native_trap_count(RL_NATIVE_BANK), before + 1);
    CHECK_EQ(rl_arm64_native_trap_count(RL_NATIVE_EXIT), exits);
}

TEST(native_trap_hits_are_counted_per_site)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    rl_arm64_native_site sites[2] = {
        {RL_NATIVE_CTR, 3, 0x7100, 0x7110},
        {RL_NATIVE_CTR, 3, 0x7200, 0x7210},
    };
    CHECK_EQ(rl_arm64_native_add_sites(sites, 2, 0), 0);
    static _Alignas(64) char nt[4096];
    static rl_ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 3; i++)
        rl_arm64_native_trap_site(&c, 0x7110, nt);
    rl_arm64_native_trap_site(&c, 0x7210, nt);
    CHECK_EQ(rl_arm64_native_site_hits(0x7100), 3);
    CHECK_EQ(rl_arm64_native_site_hits(0x7200), 1);
    CHECK_EQ(rl_arm64_native_site_hits(0x9999), 0);
}

TEST(native_trap_counts_by_site_kind)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    rl_arm64_native_site sites[3] = {
        {RL_NATIVE_CTR, 3, 0x400, 0x4000},
        {RL_NATIVE_CNTFRQ, 4, 0x500, 0x5000},
        {RL_NATIVE_THREAD_REGISTER, 0xd53bd060 | 5, 0x600, 0x6000},
    };
    CHECK_EQ(rl_arm64_native_add_sites(sites, 3, 0), 0);
    static _Alignas(64) char nt[4096];
    static rl_ctx c;
    memset(&c, 0, sizeof c);
    uint64_t ctr = rl_arm64_native_trap_count(RL_NATIVE_CTR), frq = rl_arm64_native_trap_count(RL_NATIVE_CNTFRQ);
    uint64_t tls = rl_arm64_native_trap_count(RL_NATIVE_THREAD_REGISTER);
    CHECK_EQ(rl_arm64_native_trap_site(&c, 0x4000, nt), 0x4000);
    CHECK_EQ(rl_arm64_native_trap_site(&c, 0x4000, nt), 0x4000);
    CHECK_EQ(rl_arm64_native_trap_site(&c, 0x5000, nt), 0x5000);
    CHECK_EQ(rl_arm64_native_trap_site(&c, 0x6000, nt), 0x6000);
    CHECK_EQ(rl_arm64_native_trap_count(RL_NATIVE_CTR), ctr + 2);
    CHECK_EQ(rl_arm64_native_trap_count(RL_NATIVE_CNTFRQ), frq + 1);
    CHECK_EQ(rl_arm64_native_trap_count(RL_NATIVE_THREAD_REGISTER), tls + 1);
    CHECK_EQ(rl_arm64_native_trap_count(99), 0);
}
#endif

/* Stage 6 integration: the real patched entry island, driven by a guest that calls the patched function (HOOK_TEXT in
 * relift-cpu-arm64's native tests). Entry hook: displaced word once, F+4 once, x30 return; replacement: F never runs. */
static uint64_t hook_say(rl_ctx *c, uint8_t *mem, void *user)
{
    (void)mem;
    (void)user;
    char b[64];
    int n = snprintf(b, sizeof b, "HOOK called x0=%llu x1=%llu\n", (unsigned long long)c->x[0],
                     (unsigned long long)c->x[1]);
    if (write(1, b, (size_t)n) < 0)
        return 0;
    return c->x[0] + c->x[1];
}

static int run_hook_program(const uint8_t *image, size_t size, const rl_switch_native_module *nat, bool replace,
                            char *out, size_t n, int *status)
{
    rl_switch_module m = {.name = "main", .base = BASE, .image = image, .image_size = size, .text_size = 0x1000,
                          .ro_off = 0x1000, .ro_size = 0x1000, .data_off = 0x2000, .data_size = 0x1000};
    rl_switch_program p = {.modules = &m, .module_count = 1, .entry = BASE, .address_space_type = 3, .main_prio = 44,
                           .main_stack_size = 0x100000, .program_id = 0x0100000000012350ull + (replace ? 1 : 0)};
    static rl_arm64_native_hook tab[1];
    tab[0] = (rl_arm64_native_hook){hook_say, NULL, replace ? 1 : 0};
    g_run_hooks = tab;
    g_run_nhooks = 1;
    int r = run_program_native(&p, nat, false, 60, out, n, status);
    g_run_hooks = NULL;
    g_run_nhooks = 0;
    return r;
}

static size_t count_of(const char *s, const char *needle)
{
    size_t k = 0;
    for (const char *p = s; (p = strstr(p, needle)) != NULL; p += strlen(needle))
        k++;
    return k;
}

TEST(native_patched_entry_island_runs_an_entry_hook_displaced_word_once_then_f_plus_4_and_returns_to_x30)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    CHECK_EQ(run_hook_program(hooke_image, sizeof hooke_image, hooke_native, false, out, sizeof out, &status), 0);
    CHECK(WIFEXITED(status));
    CHECK_EQ(count_of(out, "HOOK called x0=5 x1=6"), 1);
    CHECK(strstr(out, "PASS hook") != NULL); /* x20 == 1 (displaced add once), x22 == 2 (F+4 once), x0 == 5, back after bl */
    CHECK(strstr(out, "FAIL hook") == NULL);
    CHECK_EQ(WEXITSTATUS(status), 0);
}

TEST(native_patched_entry_island_runs_a_replacement_hook_and_returns_to_x30_without_running_f)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    static char out[1 << 16];
    int status = 0;
    CHECK_EQ(run_hook_program(hookr_image, sizeof hookr_image, hookr_native, true, out, sizeof out, &status), 0);
    CHECK(WIFEXITED(status));
    CHECK_EQ(count_of(out, "HOOK called x0=5 x1=6"), 1);
    CHECK(strstr(out, "PASS hook") != NULL); /* x0 == 11, x20 == x22 == 0, back after bl */
    CHECK(strstr(out, "FAIL hook") == NULL);
    CHECK_EQ(WEXITSTATUS(status), 0);
}

#if defined(__aarch64__) && !defined(_WIN32) && !defined(__APPLE__)
/* A child that has an entry site of the table slot 0 trap: true when no hook ran (fatal, or the guest does not resume). */
static int entry_trap_is_refused(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        rl_arm64_native_site site = {RL_NATIVE_ENTRY, 0, 0x100, 0x1000};
        static _Alignas(64) char nt[4096];
        static rl_ctx c;
        if (rl_arm64_native_add_sites(&site, 1, 0) != 0)
            _exit(44);
        _exit(rl_arm64_native_trap_site(&c, 0x1000, nt) == 0 ? 42 : 43);
    }
    int st = 0;
    return waitpid(pid, &st, 0) == pid && !(WIFEXITED(st) && WEXITSTATUS(st) == 43);
}
#endif

TEST(native_loader_validates_the_entry_hook_table_and_rejects_an_absent_or_short_one)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    rl_arm64_native_hook ok[1] = {{hook_say, NULL, 0}};
    rl_arm64_native_hook nofn[1] = {{NULL, NULL, 0}};
    CHECK_EQ(rl_switch_set_native(hooke_native, 1, ORIGIN, NULL, 0), -1); /* entry sites, no table */
    CHECK_EQ(rl_switch_set_native(hooke_native, 1, ORIGIN, ok, 0), -1);
    CHECK_EQ(rl_switch_set_native(hooke_native, 1, ORIGIN, NULL, 1), -1);
    CHECK_EQ(rl_switch_set_native(hooke_native, 1, ORIGIN, nofn, 1), -1); /* NULL fn */
    CHECK_EQ(rl_switch_set_native(hooke_native, 1, ORIGIN, ok, 1), 0);
    CHECK_EQ(rl_switch_set_native(NULL, 0, 0, NULL, 0), -1);
}

#if defined(__aarch64__) && !defined(_WIN32) && !defined(__APPLE__)
TEST(native_loader_leaves_no_stale_hook_after_a_new_or_failed_set_native)
{
    if (!T_PREREQUISITE("native ARM64 execution", rl_arm64_native_host()))
        return;
    rl_arm64_native_hook ok[1] = {{hook_add, NULL, 1}};
    CHECK_EQ(rl_switch_set_native(hooke_native, 1, ORIGIN, ok, 1), 0);
    CHECK_EQ(rl_switch_set_native(kat_native, 1, ORIGIN, NULL, 0), 0); /* no entry sites: no table, old one gone */
    CHECK(entry_trap_is_refused());
    CHECK_EQ(rl_switch_set_native(hooke_native, 1, ORIGIN, ok, 1), 0);
    CHECK_EQ(rl_switch_set_native(hooke_native, 1, ORIGIN, NULL, 0), -1); /* failed set also clears */
    CHECK(entry_trap_is_refused());
}
#endif
