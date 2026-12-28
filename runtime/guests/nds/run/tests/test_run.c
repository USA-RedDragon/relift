/**
 * @file test_run.c
 * @brief Both CPUs on the Nintendo DS machine with hand-written lifted
 * functions: the boot state, a word each way over the IPC FIFO, halts that
 * end the run, an entry check that goes on in another unit's function, and
 * one that finds no lifted code and stops the program.
 */
#include "cpu.h"
#include "nds_int.h"
#include "runner.h"
#include "stop_report.h"
#include <relift/audio.h>
#include <relift/settings.h>

#include <string.h>

#include "gdbstub.h"

static const rl_guest_desc test_guest = {
    .name = "nds-run-test",
    .page_size = 0x1000,
    .address_bits = 32,
    .tick_hz = RL_NDS_TICK_HZ,
};

#define FCNT 0x04000184u
#define FSEND 0x04000188u
#define FRECV 0x04100000u
#define HALTCNT 0x04000301u
#define RESULT 0x02100000u
#define ENTRY9 0x02000000u
#define ENTRY7 0x02380000u
#define CODE_LEN 8u

static struct {
    uint32_t boot_sp9, boot_lr7, boot_mode9;
    int exits;
    unsigned static_hits, overlay_hits;
    bool other_bytes;
    /** @brief count mode: each CPU counts r0 to COUNT_N with a sync point per round, then halts. */
    bool count;
    uint64_t cycles[2];
    /** @brief Rounds the ARM9 has counted, for the debugger client to attach mid-run. */
    uint32_t progress;
    /** @brief count mode: the ARM9 has waited for the debugger's stop request. */
    bool held;
} T;

#if defined(RL_DEBUG_STUB)
/** @brief count mode: the ARM9 holds an eighth of the way in until the debugger asks for a stop, so the stop is mid-run however fast the host counts. */
static bool g_await_debugger;
#endif

/** @brief Rounds of the count mode. */
#define COUNT_N 20000000u

/** @brief The cartridge: a header with both binaries of CODE_LEN bytes; the ARM9's first byte is `first9`. */
static uint8_t g_rom[0x400];

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void make_rom(uint8_t first9)
{
    memset(g_rom, 0, sizeof g_rom);
    put32(g_rom + 0x20, 0x200);
    put32(g_rom + 0x24, ENTRY9);
    put32(g_rom + 0x28, ENTRY9);
    put32(g_rom + 0x2C, CODE_LEN);
    put32(g_rom + 0x30, 0x300);
    put32(g_rom + 0x34, ENTRY7);
    put32(g_rom + 0x38, ENTRY7);
    put32(g_rom + 0x3C, CODE_LEN);
    for (unsigned i = 0; i < CODE_LEN; i++) {
        g_rom[0x200 + i] = (uint8_t)(0x90 + i);
        g_rom[0x300 + i] = (uint8_t)(0x70 + i);
    }
    g_rom[0x200] = first9;
}

/** @brief Polls until the FIFO holds a word, at most a while. */
static void wait_recv(rl_ctx *c, uint8_t *mem)
{
    for (int n = 0; n < 100000 && (rl_nds_cpu_read(c, mem, FCNT, 2) & 0x100); n++)
        c->time.budget -= 4;
}

static uint64_t arm9_body(rl_ctx *c, uint8_t *mem)
{
    T.boot_sp9 = c->r[13];
    T.boot_mode9 = c->m;
    rl_nds_cpu_write(c, mem, FCNT, 2, 0x8000);
    rl_nds_cpu_write(c, mem, FSEND, 4, 0x1234);
    wait_recv(c, mem);
    uint32_t v = (uint32_t)rl_nds_cpu_read(c, mem, FRECV, 4);
    rl_nds_cpu_write(c, mem, RESULT, 4, v);
    rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 7, 0, 4), 0, 1);
    return RL_OK;
}

/** @brief The count mode of either CPU: r0 counts to COUNT_N, a sync point each round at pc + 4. */
static int count_body(rl_ctx *c, uint8_t *mem, uint32_t pc, unsigned cpu)
{
    c->r[0] = 0;
    c->r[6] = 0x60u + cpu;
    while (c->r[0] < COUNT_N) {
        c->r[0]++;
        c->time.budget -= 2;
        if (cpu == RL_NDS_ARM9 && !(c->r[0] & 0xfff)) {
            __atomic_store_n(&T.progress, c->r[0], __ATOMIC_RELEASE);
#if defined(RL_DEBUG_STUB)
            if (g_await_debugger && !T.held && c->r[0] >= COUNT_N / 8) {
                T.held = true;
                for (int i = 0; i < 100000 && !__atomic_load_n(&rl_gdb_stopping, __ATOMIC_ACQUIRE); i++)
                    rl_sleep_ns(100000);
            }
#endif
        }
        if (c->time.budget <= 0 && rl_sync(c, mem, pc + 4u) != RL_OK)
            return RL_PENDING;
    }
    T.cycles[cpu] = rl_sched_cycles(((rl_nds_arm *)c->machine)->k);
    return RL_OK;
}

static uint64_t arm9_main(rl_ctx *c, uint8_t *mem)
{
    if (rl_nds_cpu_enter(c, 0, 0))
        return rl_nds_cpu_variant(c, ENTRY9, 0)(c, mem);
    T.static_hits++;
    if (T.count) {
        if (count_body(c, mem, ENTRY9, RL_NDS_ARM9) != RL_OK)
            return RL_PENDING;
        rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 7, 0, 4), 0, 1);
        return RL_OK;
    }
    return arm9_body(c, mem);
}

/** @brief The ARM9's function of the second unit at the same entry, lifted from other bytes. */
static uint64_t arm9_other(rl_ctx *c, uint8_t *mem)
{
    if (rl_nds_cpu_enter(c, 2, 0))
        return rl_nds_cpu_variant(c, ENTRY9, 0)(c, mem);
    T.overlay_hits++;
    T.other_bytes = true;
    return arm9_body(c, mem);
}

static uint64_t arm7_main(rl_ctx *c, uint8_t *mem)
{
    if (rl_nds_cpu_enter(c, 1, 0))
        return rl_nds_cpu_variant(c, ENTRY7, 0)(c, mem);
    if (T.count) {
        if (count_body(c, mem, ENTRY7, RL_NDS_ARM7) != RL_OK)
            return RL_PENDING;
        rl_nds_cpu_write(c, mem, HALTCNT, 1, 0x80);
        return RL_OK;
    }
    T.boot_lr7 = c->r[14];
    rl_nds_cpu_write(c, mem, FCNT, 2, 0x8000);
    wait_recv(c, mem);
    uint32_t v = (uint32_t)rl_nds_cpu_read(c, mem, FRECV, 4);
    rl_nds_cpu_write(c, mem, FSEND, 4, v + 1);
    rl_nds_cpu_write(c, mem, HALTCNT, 1, 0x80);
    return RL_OK;
}

static uint8_t g_blob9[CODE_LEN], g_blob7[CODE_LEN], g_blob9b[CODE_LEN];
static rl_unit g_units[3];
static rl_nds_fn g_fns[3];
static rl_nds_unit g_nds_units[3];
static rl_nds_program g_prog;

static void on_exit_code(uint32_t code)
{
    (void)code;
    T.exits++;
}

/** @brief The program: unit 0 the ARM9 static, 1 the ARM7 static, 2 another ARM9 unit at the same entry lifted from bytes with first byte 0x55. */
static void make_program(void)
{
    for (unsigned i = 0; i < CODE_LEN; i++) {
        g_blob9[i] = (uint8_t)(0x90 + i);
        g_blob7[i] = (uint8_t)(0x70 + i);
        g_blob9b[i] = (uint8_t)(0x90 + i);
    }
    g_blob9b[0] = 0x55;
    rl_fn fns[3] = {arm9_main, arm7_main, arm9_other};
    const uint8_t *blobs[3] = {g_blob9, g_blob7, g_blob9b};
    uint32_t cpus[3] = {RL_NDS_ARM9, RL_NDS_ARM7, RL_NDS_ARM9};
    uint32_t at[3] = {ENTRY9, ENTRY7, ENTRY9};
    for (unsigned u = 0; u < 3; u++) {
        memset(&g_units[u], 0, sizeof g_units[u]);
        g_units[u].abi_version = RL_ABI_VERSION;
        g_units[u].ctx_size = sizeof(rl_ctx);
        g_fns[u] = (rl_nds_fn){at[u], 0, CODE_LEN, fns[u]};
        g_nds_units[u] = (rl_nds_unit){cpus[u], &g_units[u], blobs[u], &g_fns[u], 1, "test", NULL, NULL, 0};
    }
    g_prog = (rl_nds_program){g_rom, sizeof g_rom, g_nds_units, 3, "test", NULL, 0, NULL, NULL, NULL, NULL};
}

static struct {
    unsigned mode, polls, owner;
    uint64_t received, switches;
    uint32_t word, counter;
} P;

static bool poll_line(void *user, unsigned y, uint32_t *out)
{
    (void)out;
    rl_nds_run *r = user;
    if (!y)
        P.owner = 1 + rl_sched_index(rl_sched_current(r->s));
    return false;
}

enum { FIFO_WAIT, REG_COUNTER, STORE_LOOP, SYNC_WAIT, VCOUNT_WAIT, DISP_WAIT, IME_ON };

static void signal_ipc(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    nds_ipc_write(e->opaque, RL_NDS_ARM9, 0x180, 0x100, 0xffff, when);
}

static uint64_t poll_send(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *a = c->machine;
    rl_nds_cpu_write(c, mem, FCNT, 2, 0x8000);
    for (unsigned t = 64; t < 6400; t += 64) {
        rl_sched_stall(a->k, t - rl_sched_now(a->k));
        c->data_open = 0;
        (void)rl_nds_cpu_read(c, mem, FCNT, 2);
    }
    rl_nds_cpu_write(c, mem, FSEND, 4, 0x12345678);
    rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 7, 0, 4), 0, 1);
    return RL_OK;
}

static uint64_t poll_recv(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *a = c->machine;
    uint32_t addr = FCNT;
    if (P.mode == SYNC_WAIT)
        addr = 0x04000180;
    if (P.mode == VCOUNT_WAIT)
        addr = 0x04000006;
    if (P.mode == DISP_WAIT)
        addr = 0x04000004;
    rl_nds_cpu_write(c, mem, FCNT, 2, 0x8000);
    do {
        P.polls++;
        c->data_open = 0;
        c->r[0] = (uint32_t)rl_nds_cpu_read(c, mem, addr, 2);
        c->time.budget--;
        if (c->time.budget <= 0 && rl_sync(c, mem, ENTRY7 + 4u) != RL_OK)
            return RL_PENDING;
        if (P.mode == REG_COUNTER)
            c->r[3]++;
        if (P.mode == STORE_LOOP)
            rl_nds_cpu_write(c, mem, 0x03800100, 4, 0x77);
        c->time.budget -= 5;
        if (c->time.budget <= 0 && rl_sync(c, mem, ENTRY7) != RL_OK)
            return RL_PENDING;
    } while ((addr == FCNT ? (c->r[0] & 0x100) : !(c->r[0] & (P.mode == DISP_WAIT ? 2u : 1u))) && P.polls < 2000);
    P.counter = c->r[3];
    P.received = rl_sched_now(a->k);
    P.word = addr == FCNT ? (uint32_t)rl_nds_cpu_read(c, mem, FRECV, 4) : c->r[0];
    rl_nds_cpu_write(c, mem, HALTCNT, 1, 0x80);
    return RL_OK;
}

static void run_poll(unsigned mode, bool reference)
{
    static rl_nds_run r;
    memset(&P, 0, sizeof P);
    P.mode = mode;
    CHECK_EQ(rl_core_init(&test_guest, rl_arm32_cpu()), 0);
    make_rom(0x90);
    make_program();
    g_fns[0].fn = poll_send;
    g_fns[1].fn = poll_recv;
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    r.max_ticks = reference ? 100000 : 0;
    rl_event event = {.fire = signal_ipc, .opaque = r.m};
    if (mode == SYNC_WAIT)
        rl_sched_post(r.s, &event, 5601);
    if (mode == IME_ON)
        nds_irq_write(r.m, RL_NDS_ARM7, 0x208, 1, 0xffffffff, 0);
    r.m->disp.eng[0].dispcnt |= 8;
    nds_disp_set_3d(r.m, poll_line, &r);
    CHECK_EQ(rl_nds_run_start(&r), 0);
    P.switches = rl_sched_get_stats(r.s)->switches;
    if (mode == SYNC_WAIT || mode == VCOUNT_WAIT)
        CHECK_EQ(P.word, 1);
    else if (mode == DISP_WAIT)
        CHECK(P.word & 2);
    else
        CHECK_EQ(P.word, 0x12345678);
    rl_nds_run_free(&r);
}

TEST(nds_idle_status_keeps_the_poll_phase_and_observer_cpu)
{
    for (unsigned mode = FIFO_WAIT; mode <= IME_ON; mode++) {
        run_poll(mode, true);
        uint64_t tick = P.received, switches = P.switches;
        unsigned polls = P.polls, counter = P.counter, owner = P.owner;
        CHECK_EQ(owner, 1 + RL_NDS_ARM7);
        CHECK(polls > 100);
        run_poll(mode, false);
        CHECK_EQ(P.received, tick);
        CHECK_EQ(P.counter, counter);
        CHECK_EQ(P.owner, owner);
        if (mode != REG_COUNTER && mode != STORE_LOOP && mode != IME_ON) {
            CHECK(P.switches < switches / 4);
            CHECK(P.polls < polls / 4);
        } else {
            CHECK_EQ(P.polls, polls);
        }
    }
}

static int run_mode(rl_nds_run *r, uint8_t first9, bool count)
{
    memset(&T, 0, sizeof T);
    T.count = count;
    if (rl_core_init(&test_guest, rl_arm32_cpu()) != 0)
        return -1;
    make_rom(first9);
    make_program();
    if (rl_nds_run_init(r, &g_prog) != 0)
        return -1;
    rl_set_exit_hook(on_exit_code);
    int rc = rl_nds_run_start(r);
    rl_set_exit_hook(NULL);
    return rc;
}

static int run_once(rl_nds_run *r, uint8_t first9) { return run_mode(r, first9, false); }

#if !defined(_WIN32)
#include <relift/window.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>

#include <relift/frame.h>
#include <relift/nds/modal.h>
#include <relift/ports.h>

static unsigned modal_calls;
static uint16_t resumed_keys;
static bool modal_resumed;

static void check_modal(void *userdata, uint32_t *pixels, const rl_nds_input *held)
{
    rl_nds_arm *arm = userdata;
    CHECK_EQ(rl_nds_frames(arm->run->m), 0);
    if (modal_calls++ == 0) {
        CHECK_EQ(held->keys, RL_NDS_KEY_START);
        CHECK(held->touch);
        CHECK_EQ(held->touch_x, 255);
        CHECK_EQ(held->touch_y, 0);
        pixels[0] = 63;
        pixels[256 * 384 - 1] = 63u << 12;
        return;
    }
    CHECK_EQ(rl_script_frame(), 0);
    CHECK_EQ(pixels[0], 63);
    CHECK_EQ(pixels[256 * 384 - 1], 63u << 12);
    CHECK_EQ(held->keys, 0);
    CHECK(held->x && !held->touch);
}

static bool draw_modal(void *userdata, uint32_t *pixels, const rl_nds_input *held)
{
    check_modal(userdata, pixels, held);
    return modal_calls == 1;
}

static uint64_t arm9_modal(rl_ctx *c, uint8_t *mem)
{
    rl_nds_modal_run(draw_modal, c->machine);
    modal_resumed = true;
    if (modal_calls && !rl_window_backend_current()) {
        rl_nds_arm *arm = c->machine;
        while (!rl_nds_frames(arm->run->m) && rl_sched_now(arm->k) < 2 * RL_NDS_FRAME_TICKS) {
            c->time.budget = 0;
            if (rl_sync(c, mem, ENTRY9) != RL_OK)
                return RL_PENDING;
        }
        resumed_keys = arm->run->m->pad.in.keys;
    }
    return modal_calls ? RL_OK : arm9_body(c, mem);
}

static uint64_t arm7_battery(rl_ctx *c, uint8_t *mem);

static void run_modal(bool window, bool scripted)
{
    make_rom(0x90);
    make_program();
    g_fns[0].fn = arm9_modal;
    if (scripted)
        g_fns[1].fn = arm7_battery;
    modal_calls = 0;
    resumed_keys = 0;
    modal_resumed = false;
    rl_ports_script_reset();
    if (scripted)
        CHECK(rl_ports_set_script("p0+p1:p1.start,p0+p1:touch.press,p0+p1:touch.x=1,p0+p1:touch.y=-1,"
                                  "p1+p3:p1.x,1+1:p1.a"));
    else
        CHECK_EQ(unsetenv("RELIFT_INPUT_SCRIPT"), 0);
    char *argv[] = {"nds", "--no-save", "--relift-set", window ? "video=sdl3" : "video=headless",
                    "--relift-set", "video.nds_layout=stacked"};
    CHECK_EQ(rl_nds_main(&g_prog, sizeof argv / sizeof *argv, argv), scripted ? 1 : 0);
}

TEST(nds_modal_samples_entry_and_owns_both_screens_until_resume)
{
    run_modal(false, true);
    CHECK_EQ(modal_calls, 2);
    CHECK_EQ(rl_frame_count(), 5);
    CHECK_EQ(rl_script_frame(), 1);
    CHECK_EQ(resumed_keys, RL_NDS_KEY_A);
    CHECK(modal_resumed);
}


static uint64_t arm_frames(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *arm = c->machine;
    while (rl_sched_now(arm->k) < 201ull * RL_NDS_FRAME_TICKS) {
        c->time.budget = 0;
        if (rl_sync(c, mem, c->pc) != RL_OK)
            return RL_PENDING;
    }
    return RL_OK;
}

TEST(nds_png_frames_writes_all_200_requested_frames)
{
    char dir[PATH_MAX], list[1024], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "nds-png-frames.XXXXXX"));
    size_t used = 0;
    for (unsigned i = 1; i <= 200; i++)
        used += (size_t)snprintf(list + used, sizeof list - used, "%s%u", i == 1 ? "" : ",", i);
    make_rom(0x90);
    make_program();
    g_fns[0].fn = arm_frames;
    g_fns[1].fn = arm_frames;
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        char *argv[] = {"nds", "--headless", "--no-save", "--png-dir", dir, "--png-frames", list};
        _exit(rl_nds_main(&g_prog, sizeof argv / sizeof *argv, argv));
    }
    int status = 0;
    CHECK_EQ(waitpid(pid, &status, 0), pid);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 1);
    for (unsigned i = 1; i <= 200; i++) {
        snprintf(path, sizeof path, "%s/frame%06u.png", dir, i);
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        unsigned char signature[8];
        CHECK_EQ(fread(signature, 1, sizeof signature, f), sizeof signature);
        CHECK(memcmp(signature, "\x89PNG\r\n\x1a\n", sizeof signature) == 0);
        CHECK_EQ(fclose(f), 0);
        remove(path);
    }
    CHECK_EQ(rmdir(dir), 0);
}

TEST(nds_png_frames_rejects_garbage)
{
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    char *argv[] = {"nds", "--png-frames", "1junk2"};
    CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 2);
}

TEST(nds_png_frames_rejects_invalid_lists)
{
    const char *values[] = {"", "garbage", "1;2", "1 2", " 1", "1 ", ",1", "1,", "1,,2", "-1", "-0",
                            "+1", "1,-1", "0x10", "4294967296", "18446744073709551616"};
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
        char *argv[] = {"nds", "--png-frames", (char *)values[i]};
        CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 2);
    }
}

TEST(nds_png_frames_accepts_decimal_lists_and_boundaries)
{
    const char *values[] = {"0", "1", "4294967295", "0000000000000000000000000000000000000001",
                            "0,1,4294967295", "000,01,0004294967295", "1,1"};
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
        char *argv[] = {"nds", "--png-frames", (char *)values[i]};
        CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 1);
    }
}

TEST(nds_png_frames_error_names_option_and_range)
{
    int fds[2];
    CHECK_EQ(pipe(fds), 0);
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(fds[0]);
        if (dup2(fds[1], STDERR_FILENO) < 0)
            _exit(3);
        close(fds[1]);
        char *argv[] = {"nds", "--png-frames", "1;2"};
        _exit(rl_nds_main(&g_prog, 3, argv));
    }
    close(fds[1]);
    int status = 0;
    CHECK_EQ(waitpid(pid, &status, 0), pid);
    char output[2048];
    ssize_t n = read(fds[0], output, sizeof output - 1);
    CHECK(n > 0);
    output[n] = 0;
    close(fds[0]);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 2);
    CHECK(strstr(output, "--png-frames") != NULL);
    CHECK(strstr(output, "0..4294967295") != NULL);
}

TEST(nds_png_frames_rejects_numbers_above_uint32)
{
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    char *argv[] = {"nds", "--png-frames", "4294967296"};
    CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 2);
}

TEST(nds_frame_options_reject_numbers_above_uint32)
{
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    char *frames[] = {"nds", "--frames", "4294967296"};
    char *every[] = {"nds", "--png-every", "4294967296"};
    char *space[] = {"nds", "--frames", " 1"};
    CHECK_EQ(rl_nds_main(&g_prog, 3, frames), 2);
    CHECK_EQ(rl_nds_main(&g_prog, 3, every), 2);
    CHECK_EQ(rl_nds_main(&g_prog, 3, space), 2);
}

TEST(nds_peek_rejects_garbage)
{
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    char *argv[] = {"nds", "--peek", "garbage"};
    CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 2);
}

TEST(nds_peek_rejects_invalid_addresses)
{
    const char *values[] = {"", "-1", "-0", "+1", " 1", "1 ", "12junk", "0x", "09", "4294967296",
                            "0x100000000", "18446744073709551616"};
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
        char *argv[] = {"nds", "--peek", (char *)values[i]};
        CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 2);
    }
}

TEST(nds_peek_accepts_address_boundaries)
{
    const char *values[] = {"0", "0x0", "4294967295", "0xffffffff", "037777777777"};
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
        char *argv[] = {"nds", "--peek", (char *)values[i]};
        CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 1);
    }
}

TEST(nds_max_ticks_rejects_garbage)
{
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    char *argv[] = {"nds", "--max-ticks", "garbage"};
    CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 2);
}

TEST(nds_max_ticks_rejects_invalid_values)
{
    const char *values[] = {"", "-1", "-0", "+1", " 1", "1 ", "12junk", "0x", "09",
                            "18446744073709551616", "0x10000000000000000"};
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
        char *argv[] = {"nds", "--max-ticks", (char *)values[i]};
        CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 2);
    }
}

TEST(nds_max_ticks_accepts_boundaries)
{
    const char *values[] = {"0", "1", "0x10", "18446744073709551614", "0xfffffffffffffffe",
                            "18446744073709551615", "0xffffffffffffffff"};
    make_rom(0x90);
    make_program();
    g_prog.rom_len = 0;
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) {
        char *argv[] = {"nds", "--max-ticks", (char *)values[i]};
        CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 1);
    }
}

TEST(nds_invalid_rtc_time_fails_runner_start)
{
    make_rom(0x90);
    make_program();
    rl_nds_declare_settings();
    CHECK_EQ(rl_settings_set("rtc.time", "2024-257-01 00:00:00"), RL_SETTING_OK);
    char *argv[] = {"nds", "--headless", "--no-save"};
    CHECK_EQ(rl_nds_main(&g_prog, 3, argv), 2);
}

TEST(nds_max_ticks_uint64_max_does_not_stop_immediately)
{
    make_rom(0x90);
    make_program();
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        char *argv[] = {"nds", "--headless", "--no-save", "--max-ticks", "18446744073709551615"};
        _exit(rl_nds_main(&g_prog, 5, argv));
    }
    int status = 0;
    CHECK_EQ(waitpid(pid, &status, 0), pid);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
}

TEST(nds_peek_reports_address_boundaries)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "nds-peek-boundary.XXXXXX"));
    snprintf(path, sizeof path, "%s/output", dir);
    make_rom(0x90);
    make_program();
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        if (!freopen(path, "w", stdout))
            _exit(3);
        char *argv[] = {"nds", "--headless", "--no-save", "--peek", "0", "--peek", "0xffffffff"};
        int rc = rl_nds_main(&g_prog, 7, argv);
        fflush(stdout);
        _exit(rc);
    }
    int status = 0;
    CHECK_EQ(waitpid(pid, &status, 0), pid);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    bool zero = false, max = false;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        zero |= strncmp(line, "peek 0x00000000 = ", 18) == 0;
        max |= strncmp(line, "peek 0xffffffff = ", 18) == 0;
    }
    CHECK_EQ(fclose(f), 0);
    CHECK_EQ(remove(path), 0);
    CHECK_EQ(rmdir(dir), 0);
    CHECK(zero);
    CHECK(max);
}

TEST(nds_peek_reports_every_requested_address)
{
    char dir[PATH_MAX], path[PATH_MAX + 32];
    CHECK(t_mkdtemp(dir, sizeof dir, "nds-peek.XXXXXX"));
    snprintf(path, sizeof path, "%s/output", dir);
    make_rom(0x90);
    make_program();
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        if (!freopen(path, "w", stdout))
            _exit(3);
        char *argv[43] = {"nds", "--headless", "--no-save"};
        for (size_t i = 0; i < 20; i++) {
            argv[3 + i * 2] = "--peek";
            argv[4 + i * 2] = "0x02000000";
        }
        int rc = rl_nds_main(&g_prog, 43, argv);
        fflush(stdout);
        _exit(rc);
    }
    int status = 0;
    CHECK_EQ(waitpid(pid, &status, 0), pid);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    unsigned count = 0;
    char line[256];
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "peek ", 5))
            count++;
    fclose(f);
    remove(path);
    CHECK_EQ(rmdir(dir), 0);
    CHECK_EQ(count, 20);
}

static atomic_bool backup_live, background_returned;
static char battery_path[PATH_MAX + 16];
static bool saved_in_event, saved_before_halt, shutdown_pending, shutdown_before_tick;

static void write_backup(nds_backup *b, uint8_t byte)
{
    nds_bk_byte(b, 0x06, false, 0);
    nds_bk_byte(b, 0x02, true, 0);
    nds_bk_byte(b, 0x00, true, 0);
    nds_bk_byte(b, byte, false, 0);
}

static uint64_t arm9_battery(rl_ctx *c, uint8_t *mem)
{
    rl_nds_arm *arm = c->machine;
    nds_backup *b = &arm->run->m->cart.bk;
    write_backup(b, 0x51);
    atomic_store_explicit(&backup_live, true, memory_order_relaxed);
    uint64_t deadline = rl_clock_ns() + 3000000000ull;
    while (!atomic_load_explicit(&background_returned, memory_order_relaxed) && rl_clock_ns() < deadline) {
        write_backup(b, 0x51);
        sched_yield();
    }
    /* Change the image again before the emulation thread can service the request. */
    write_backup(b, 0x52);
    if (shutdown_pending) {
        /* Return without reaching the scheduled save. The emulation thread must drain it on exit. */
        shutdown_before_tick = rl_sched_now(arm->k) < RL_NDS_FRAME_TICKS;
        saved_before_halt = access(battery_path, F_OK) == 0;
        return RL_OK;
    }
    while (rl_sched_now(arm->k) < 2 * RL_NDS_FRAME_TICKS && access(battery_path, F_OK) != 0) {
        c->time.budget = 0;
        if (rl_sync(c, mem, ENTRY9) != RL_OK)
            return RL_PENDING;
    }
    FILE *f = fopen(battery_path, "rb");
    saved_before_halt = f && fgetc(f) == 0x52;
    if (f)
        fclose(f);
    return RL_OK;
}

static uint64_t arm7_battery(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_OK;
}

static int test_window_init(void) { return 0; }
static void test_window_wake(void) {}

TEST(nds_modal_skips_unattended_headless)
{
    run_modal(false, false);
    CHECK_EQ(modal_calls, 0);
    CHECK(modal_resumed);
}

static bool wait_for_a(void *user, uint32_t *pixels, const rl_nds_input *held)
{
    (void)user;
    (void)pixels;
    return !(held->keys & RL_NDS_KEY_A);
}

static uint64_t arm9_wait(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    rl_nds_modal_run(wait_for_a, NULL);
    _exit(42);
}

static const char *modal_script;

static void modal_timeout(void)
{
    alarm(3);
    make_rom(0x90);
    make_program();
    g_fns[0].fn = arm9_wait;
    rl_ports_script_reset();
    if (!rl_ports_set_script(modal_script))
        _exit(43);
    char *argv[] = {"nds", "--no-save", "--headless", "--frames", "1", "--max-ticks", "1000000"};
    rl_nds_main(&g_prog, sizeof argv / sizeof *argv, argv);
    _exit(44);
}

TEST(nds_modal_headless_exhaustion_and_stuck_release_are_bounded)
{
    modal_script = "p0+p1:p1.b";
    check_stop_report(modal_timeout, "nds", "headless modal timed out waiting for completion");
    modal_script = "0+1:p1.a";
    check_stop_report(modal_timeout, "nds", "headless modal timed out waiting for release");
}

static unsigned modal_presents;
static bool close_modal;

static rl_window *modal_open(const char *title, uint32_t width, uint32_t height)
{
    (void)title;
    (void)width;
    (void)height;
    static rl_window win;
    win.b = rl_window_backend_current();
    return &win;
}

static void modal_size(rl_window *win, uint32_t *width, uint32_t *height)
{
    (void)win;
    *width = 256;
    *height = 384;
}

static void modal_present(rl_window *win, const uint8_t *rgb, uint32_t width, uint32_t height, uint32_t sw, uint32_t sh)
{
    if (close_modal && modal_presents == 1)
        rl_window_emit(win, RL_WINDOW_CLOSE);
    (void)sw;
    (void)sh;
    if (!modal_presents++) {
        CHECK_EQ(modal_calls, 1);
        CHECK_EQ(width, 256);
        CHECK_EQ(height, 384);
        CHECK_EQ(rgb[0], 255);
        CHECK_EQ(rgb[256 * 384 * 3 - 1], 255);
    }
}

static void modal_close(rl_window *win) { (void)win; }
static void modal_loop(bool (*done)(void *), void *user)
{
    while (!done(user))
        sched_yield();
}

static void run_modal_window(void)
{
    static const rl_window_backend backend = {
        .name = "test-nds-modal", .init = test_window_init, .run = modal_loop, .wake = test_window_wake,
        .open = modal_open, .size = modal_size, .present_rgb = modal_present, .close = modal_close,
    };
    const char *video = getenv(RL_WINDOW_ENV);
    char *saved_video = video ? strdup(video) : NULL;
    CHECK(!video || saved_video);
    CHECK_EQ(unsetenv(RL_WINDOW_ENV), 0);
    rl_window_set_backend(&backend);
    run_modal(true, true);
    rl_window_set_backend(NULL);
    if (saved_video) {
        int restored = setenv(RL_WINDOW_ENV, saved_video, 1);
        free(saved_video);
        CHECK_EQ(restored, 0);
    }
    CHECK(modal_presents > 0);
    CHECK_EQ(modal_calls, 2);
    CHECK(modal_resumed);
}


TEST(nds_modal_first_window_picture_is_from_arm9_entry)
{
    run_modal_window();
}

TEST(nds_modal_window_close_while_draining_exits_instead_of_resuming)
{
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        close_modal = true;
        run_modal_window();
        _exit(42);
    }
    int status;
    CHECK_EQ(waitpid(child, &status, 0), child);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
}

static void test_window_run(bool (*done)(void *), void *user)
{
    while (!atomic_load_explicit(&backup_live, memory_order_relaxed) && !done(user))
        sched_yield();
    if (!done(user)) {
        rl_window_emit(NULL, RL_WINDOW_BACKGROUND);
        saved_in_event = access(battery_path, F_OK) == 0;
    }
    atomic_store_explicit(&background_returned, true, memory_order_relaxed);
}

static void run_background_save(bool return_before_tick)
{
    static const rl_window_backend backend = {
        .name = "test-nds-background", .init = test_window_init, .run = test_window_run, .wake = test_window_wake,
    };
    char dir[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "nds-battery.XXXXXX"));
    snprintf(battery_path, sizeof battery_path, "%s/backup.sav", dir);
    make_rom(0x90);
    make_program();
    g_fns[0].fn = arm9_battery;
    g_fns[1].fn = arm7_battery;
    g_prog.save = battery_path;
    atomic_store(&backup_live, false);
    atomic_store(&background_returned, false);
    saved_in_event = saved_before_halt = false;
    shutdown_pending = return_before_tick;
    shutdown_before_tick = false;
    char *argv[] = {"nds", "--relift-set", "save.type=eeprom512"};
    const char *env = getenv(RL_WINDOW_ENV);
    char *old_video = env ? strdup(env) : NULL;
    CHECK_EQ(setenv(RL_WINDOW_ENV, "sdl3", 1), 0);
    rl_window_set_backend(&backend);
    int rc = rl_nds_main(&g_prog, sizeof argv / sizeof *argv, argv);
    if (old_video) {
        setenv(RL_WINDOW_ENV, old_video, 1);
        free(old_video);
    } else {
        unsetenv(RL_WINDOW_ENV);
    }
    rl_window_set_backend(NULL);
    FILE *f = fopen(battery_path, "rb");
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(fgetc(f), 0x52);
        CHECK_EQ(fseek(f, 0, SEEK_END), 0);
        CHECK_EQ(ftell(f), 512);
        CHECK_EQ(fclose(f), 0);
    }
    remove(battery_path);
    CHECK_EQ(rmdir(dir), 0);
    CHECK_EQ(rc, 1); /* Both lifted functions return without entering HALT. */
    CHECK(atomic_load(&backup_live));
    CHECK(!saved_in_event);
    CHECK_EQ(saved_before_halt, !return_before_tick);
    if (return_before_tick)
        CHECK(shutdown_before_tick);
}

TEST(nds_background_save_runs_on_the_emulation_thread_at_a_safe_point)
{
    run_background_save(false);
}

TEST(nds_shutdown_flushes_a_background_save_pending_before_the_first_tick)
{
    run_background_save(true);
}
#endif

#if defined(__linux__)
static unsigned until_spawn_failure;
static rl_arm32_fetch_fn *installed_fetch;
void __real_rl_arm32_set_fetch_hook(rl_arm32_fetch_fn *);
void __wrap_rl_arm32_set_fetch_hook(rl_arm32_fetch_fn *);
void __wrap_rl_arm32_set_fetch_hook(rl_arm32_fetch_fn *fn)
{
    installed_fetch = fn;
    __real_rl_arm32_set_fetch_hook(fn);
}
int __real_rl_sched_spawn(rl_sched_cpu *, rl_sched_body *, void *);
int __wrap_rl_sched_spawn(rl_sched_cpu *, rl_sched_body *, void *);
int __wrap_rl_sched_spawn(rl_sched_cpu *k, rl_sched_body *body_fn, void *arg)
{
    if (until_spawn_failure && !--until_spawn_failure)
        return -1;
    return __real_rl_sched_spawn(k, body_fn, arg);
}

static int64_t previous_fetch(rl_ctx *c, uint32_t addr, unsigned width, unsigned seq)
{
    (void)c;
    (void)addr;
    (void)width;
    (void)seq;
    return 77;
}

TEST(nds_second_fiber_failure_preserves_previous_hooks)
{
    static rl_nds_run r;
    rl_arm32_set_fetch_hook(previous_fetch);
    until_spawn_failure = 2;
    CHECK_EQ(run_once(&r, 0x90), -1);
    CHECK_EQ(until_spawn_failure, 0);
    CHECK(installed_fetch == previous_fetch);
    CHECK_EQ(rl_arm32_fetch_slow(r.cpu[0].c, ENTRY9, 2, 0), 77);
    CHECK(!rl_dispatch_find(ENTRY9) && !rl_dispatch_find(ENTRY7) && !rl_dispatch_image());
    rl_nds_run_free(&r);
    CHECK_EQ(run_once(&r, 0x90), 0);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, RESULT, 4), 0x1235u);
    rl_nds_run_free(&r);
}
#endif

TEST(nds_run_boots_both_cpus_and_trades_words_over_the_fifo)
{
    static rl_nds_run r;
    CHECK_EQ(run_once(&r, 0x90), 0);
    CHECK_EQ(T.boot_sp9, 0x03002F7Cu);
    CHECK_EQ(T.boot_mode9, RL_ARM32_SYS);
    CHECK_EQ(T.boot_lr7, ENTRY7);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, RESULT, 4), 0x1235u);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, 0x027FFE24u, 4), ENTRY9);
    CHECK_EQ(r.cpu[RL_NDS_ARM9].stopped, 1);
    CHECK_EQ(r.cpu[RL_NDS_ARM7].stopped, 1);
    CHECK_EQ(r.cpu[RL_NDS_ARM9].stats.compares, 1);
    CHECK(!T.other_bytes);
    rl_nds_run_free(&r);
}

/** @brief Offsets of the DSi binaries in the synthetic DSi cartridge and their RAM addresses. */
#define DSI_ARM9I_OFF 0x1000u
#define DSI_ARM7I_OFF 0x1100u
#define DSI_ARM9I_RAM 0x02400000u
#define DSI_ARM7I_RAM 0x02E80000u

static uint8_t g_dsi_rom[0x1400];

/** @brief make_rom's cartridge with a DSi header: unit code, MBK settings, SCFG_EXT7 word and an ARM9i and an ARM7i binary. */
static void make_dsi_rom(uint8_t unit, uint32_t ext7)
{
    memset(g_dsi_rom, 0, sizeof g_dsi_rom);
    make_rom(0x90);
    memcpy(g_dsi_rom, g_rom, sizeof g_rom);
    g_dsi_rom[0x12] = unit;
    g_dsi_rom[0x1C] = 1;
    uint32_t mbk[5] = {0x8D898581u, 0x0C080400u, 0x18141008u, 0x84808C88u, 0x94909C98u};
    for (unsigned i = 0; i < 5; i++)
        put32(g_dsi_rom + 0x180 + 4 * i, mbk[i]);
    uint32_t win9[3] = {0x03000000u, 0x07C03000u, 0x07C03000u}, win7[3] = {0x03000000u, 0x07800000u, 0x07800000u};
    for (unsigned i = 0; i < 3; i++) {
        put32(g_dsi_rom + 0x194 + 4 * i, win9[i]);
        put32(g_dsi_rom + 0x1A0 + 4 * i, win7[i]);
    }
    put32(g_dsi_rom + 0x1AC, 0x00FCFF0Fu);
    g_dsi_rom[0x1AF] = 2;
    put32(g_dsi_rom + 0x1B8, ext7);
    put32(g_dsi_rom + 0x1C0, DSI_ARM9I_OFF);
    put32(g_dsi_rom + 0x1C8, DSI_ARM9I_RAM);
    put32(g_dsi_rom + 0x1CC, CODE_LEN);
    put32(g_dsi_rom + 0x1D0, DSI_ARM7I_OFF);
    put32(g_dsi_rom + 0x1D8, DSI_ARM7I_RAM);
    put32(g_dsi_rom + 0x1DC, CODE_LEN);
    for (unsigned i = 0; i < CODE_LEN; i++) {
        g_dsi_rom[DSI_ARM9I_OFF + i] = (uint8_t)(0xA0 + i);
        g_dsi_rom[DSI_ARM7I_OFF + i] = (uint8_t)(0xB0 + i);
    }
}

/** @brief Initializes a run of the synthetic DSi cartridge without running it; returns rl_nds_run_init's result. */
static int init_dsi(rl_nds_run *r, uint8_t unit, uint32_t ext7, const char *console)
{
    memset(&T, 0, sizeof T);
    if (rl_core_init(&test_guest, rl_arm32_cpu()) != 0)
        return -2;
    rl_nds_declare_settings();
    if (rl_settings_set("console.mode", console) != RL_SETTING_OK)
        return -3;
    make_dsi_rom(unit, ext7);
    make_program();
    g_prog.rom = g_dsi_rom;
    g_prog.rom_len = sizeof g_dsi_rom;
    return rl_nds_run_init(r, &g_prog);
}

TEST(dsi_cartridge_header_selects_initial_touch_protocol)
{
    static const struct {
        uint8_t flags;
        uint16_t penirq;
    } cases[] = {{0, 0x40}, {0x80, 0x40}, {1, 0}, {0x81, 0}};
    memset(&T, 0, sizeof T);
    CHECK_EQ(rl_core_init(&test_guest, rl_arm32_cpu()), 0);
    rl_nds_declare_settings();
    CHECK_EQ(rl_settings_set("console.mode", "dsi"), RL_SETTING_OK);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        rl_nds_run r;
        make_dsi_rom(2, 7);
        g_dsi_rom[0x1BF] = cases[i].flags;
        make_program();
        g_prog.rom = g_dsi_rom;
        g_prog.rom_len = sizeof g_dsi_rom;
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
        CHECK(rl_nds_is_dsi(r.m));
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, 0x04000136u, 2) & 0x40u, cases[i].penirq);
        rl_nds_run_free(&r);
    }
}

#ifndef _WIN32
static int camera_runner_ready(rl_nds *m)
{
    _exit(rl_nds_is_dsi(m) ? 0 : 5);
}

static void camera_runner_warning(const char *path, bool from_env, const char *warning)
{
    char log_path[1024];
    int fd = t_mkstemp(log_path, sizeof log_path, "nds_camera_log_XXXXXX");
    CHECK(fd >= 0);
    FILE *log = fdopen(fd, "w+");
    CHECK(log);
    CHECK_EQ(remove(log_path), 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        CHECK_EQ(dup2(fileno(log), STDERR_FILENO), STDERR_FILENO);
        const char *defaults[] = {"dsi.camera_image", path};
        rl_settings_game_defaults(defaults, 1);
        if (from_env)
            CHECK_EQ(setenv("RELIFT_DSI_CAMERA_IMAGE", path, 1), 0);
        else
            CHECK_EQ(unsetenv("RELIFT_DSI_CAMERA_IMAGE"), 0);
        make_dsi_rom(2, 7);
        make_program();
        g_prog.rom = g_dsi_rom;
        g_prog.rom_len = sizeof g_dsi_rom;
        char *argv[] = {"nds", "--headless", "--no-save"};
        int rc = rl_nds_main_with_slot1(&g_prog, 3, argv, camera_runner_ready);
        _exit(rc ? rc : 6);
    }
    int status;
    CHECK_EQ(waitpid(pid, &status, 0), pid);
    T_CHECK_CHILD(status, "DSi camera runner");
    CHECK_EQ(fseek(log, 0, SEEK_SET), 0);
    char output[8192];
    size_t n = fread(output, 1, sizeof output - 1, log);
    CHECK(feof(log));
    CHECK_EQ(fclose(log), 0);
    output[n] = 0;
    const char *message = strstr(output, "DSi camera image");
    if (warning) {
        CHECK(message != NULL);
        CHECK(strstr(message, warning) != NULL);
        CHECK(strstr(message + 1, "DSi camera image") == NULL);
        CHECK(strstr(message, "using grey bars") != NULL);
    } else {
        CHECK(message == NULL);
    }
}

TEST(nds_camera_image_requires_environment_opt_in)
{
    char path[1024];
    int fd = t_mkstemp(path, sizeof path, "nds_camera_runner_XXXXXX");
    CHECK(fd >= 0);
    CHECK_EQ(close(fd), 0);
    camera_runner_warning(path, false, NULL);
    camera_runner_warning(path, true, "malformed");
    CHECK_EQ(remove(path), 0);
    camera_runner_warning(path, true, "could not open");
}
#endif

static const rl_audio_backend mic_backend;
static rl_audio_input mic_input = {.b = &mic_backend};
static int mic_events;

static rl_audio_input *open_test_mic(void)
{
    if (write(mic_events, "O", 1) != 1)
        _exit(8);
    return &mic_input;
}

static unsigned read_test_mic(rl_audio_input *in, uint32_t rate, int16_t *pcm, uint32_t max)
{
    (void)in;
    (void)rate;
    (void)pcm;
    (void)max;
    return 0;
}

static void close_test_mic(rl_audio_input *in)
{
    if (in != &mic_input || write(mic_events, "C", 1) != 1)
        _exit(9);
}

static const rl_audio_backend mic_backend = {
    .name = "test-mic",
    .input_open = open_test_mic,
    .input_read = read_test_mic,
    .input_close = close_test_mic,
};

static void check_mic_runner(const char *opt_in, bool enhanced)
{
    int events[2];
    CHECK_EQ(pipe(events), 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(events[0]);
        mic_events = events[1];
        alarm(5);
        if (opt_in ? setenv("RELIFT_DSI_MIC", opt_in, 1) : unsetenv("RELIFT_DSI_MIC"))
            _exit(4);
        const char *const defaults[] = {"dsi.microphone", "true"};
        if (rl_settings_game_defaults(defaults, 1) != 1)
            _exit(5);
        make_rom(0x90);
        make_program();
        if (enhanced) {
            make_dsi_rom(2, 0x93FFFB06u);
            g_prog.rom = g_dsi_rom;
            g_prog.rom_len = sizeof g_dsi_rom;
        }
        rl_audio_set_backend(&mic_backend);
        char *argv[] = {"nds", "--headless", "--no-save", "--frames", "1"};
        _exit(rl_nds_main(&g_prog, sizeof argv / sizeof *argv, argv));
    }
    close(events[1]);
    int status = 0;
    pid_t joined = waitpid(pid, &status, 0);
    char trace[8] = {0};
    ssize_t count = read(events[0], trace, sizeof trace);
    close(events[0]);
    CHECK_EQ(joined, pid);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    bool capture = opt_in && !strcmp(opt_in, "true") && enhanced;
    CHECK_EQ(count, capture ? 2 : 0);
    if (capture)
        CHECK_EQ(memcmp(trace, "OC", 2), 0);
}

TEST(dsi_runner_opens_and_closes_capture_only_with_explicit_opt_in)
{
    check_mic_runner(NULL, true);
    check_mic_runner("invalid", true);
    check_mic_runner("false", true);
    check_mic_runner("true", false);
    check_mic_runner("true", true);
}

static uint32_t g_scfg_reads[3];

static uint64_t arm9_scfg(rl_ctx *c, uint8_t *mem)
{
    if (rl_nds_cpu_enter(c, 0, 0))
        return rl_nds_cpu_variant(c, ENTRY9, 0)(c, mem);
    g_scfg_reads[0] = (uint32_t)rl_nds_cpu_read(c, mem, 0x04004000u, 2);
    g_scfg_reads[1] = (uint32_t)rl_nds_cpu_read(c, mem, 0x04004000u, 2);
    g_scfg_reads[2] = (uint32_t)rl_nds_cpu_read(c, mem, 0x04004008u, 4);
    rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 7, 0, 4), 0, 1);
    return RL_OK;
}

TEST(nds_run_the_arm9_reads_scfg_a9rom_as_one_from_its_first_instruction)
{
    static rl_nds_run r;
    memset(&T, 0, sizeof T);
    CHECK_EQ(rl_core_init(&test_guest, rl_arm32_cpu()), 0);
    rl_nds_declare_settings();
    CHECK_EQ(rl_settings_set("console.mode", "auto"), RL_SETTING_OK);
    make_dsi_rom(2, 7);
    make_program();
    g_fns[0].fn = arm9_scfg;
    g_prog.rom = g_dsi_rom;
    g_prog.rom_len = sizeof g_dsi_rom;
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    rl_set_exit_hook(on_exit_code);
    rl_nds_run_start(&r);
    rl_set_exit_hook(NULL);
    CHECK_EQ(g_scfg_reads[0], 1);
    CHECK_EQ(g_scfg_reads[1], 1);
    CHECK_EQ(g_scfg_reads[2] & 0x8307F100u, 0x8307F100u);
    rl_nds_run_free(&r);
}

static rl_nds_run g_clk_run;
static uint64_t g_clk_ticks[3];
static uint8_t g_clk_waits[3];

/** @brief Ticks that n cycles of lifted code take on the ARM9, charged as lifted code charges them (budget). */
static uint64_t lifted_cycles(rl_ctx *c, int64_t n)
{
    rl_sched_cpu *k = g_clk_run.cpu[RL_NDS_ARM9].k;
    uint64_t t0 = rl_sched_now(k);
    c->time.budget -= n;
    return rl_sched_now(k) - t0;
}

static uint64_t arm9_clk(rl_ctx *c, uint8_t *mem)
{
    if (rl_nds_cpu_enter(c, 0, 0))
        return rl_nds_cpu_variant(c, ENTRY9, 0)(c, mem);
    g_clk_ticks[0] = lifted_cycles(c, 100);
    g_clk_waits[0] = c->waits[0x08 * 6];
    rl_nds_cpu_write(c, mem, 0x04004004u, 2, 0x85);
    g_clk_ticks[1] = lifted_cycles(c, 100);
    g_clk_waits[1] = c->waits[0x08 * 6];
    rl_nds_cpu_write(c, mem, 0x04004004u, 2, 0x84);
    g_clk_ticks[2] = lifted_cycles(c, 100);
    g_clk_waits[2] = c->waits[0x08 * 6];
    rl_nds_cpu_cp_write(c, RL_CP15_KEY(0, 7, 0, 4), 0, 1);
    return RL_OK;
}

/**
 * Lifted code bakes the ARM9's cycles into its blocks at 67 MHz; after SCFG_CLK bit 0 the same charge takes half the
 * ticks, and a code fetch from the bus (the GBA slot region) costs twice the cycles, the same ticks.
 */
TEST(nds_run_lifted_cycles_take_half_the_ticks_at_134_mhz)
{
    memset(&T, 0, sizeof T);
    CHECK_EQ(rl_core_init(&test_guest, rl_arm32_cpu()), 0);
    rl_nds_declare_settings();
    CHECK_EQ(rl_settings_set("console.mode", "auto"), RL_SETTING_OK);
    make_dsi_rom(2, 7);
    make_program();
    g_fns[0].fn = arm9_clk;
    g_prog.rom = g_dsi_rom;
    g_prog.rom_len = sizeof g_dsi_rom;
    CHECK_EQ(rl_nds_run_init(&g_clk_run, &g_prog), 0);
    rl_set_exit_hook(on_exit_code);
    rl_nds_run_start(&g_clk_run);
    rl_set_exit_hook(NULL);
    CHECK_EQ(g_clk_ticks[0], 100);
    CHECK_EQ(g_clk_ticks[1], 50);
    CHECK_EQ(g_clk_ticks[2], 100);
    CHECK(g_clk_waits[0] > 0);
    CHECK_EQ(g_clk_waits[1], 2 * g_clk_waits[0]);
    CHECK_EQ(g_clk_waits[2], g_clk_waits[0]);
    rl_nds_run_free(&g_clk_run);
}

TEST(nds_run_boots_a_dsi_enhanced_cartridge_in_dsi_mode)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 2, 0x00000007u, "auto"), 0);
    rl_nds *m = r.m;
    CHECK(rl_nds_is_dsi(m));
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004000u, 2), 1);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004008u, 4) & ~0x03000000u, 0x8007F100u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM7, 0x04004008u, 4), 0);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004040u, 4), 0x8D898581u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004044u, 4), 0x0C080400u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004048u, 4), 0x18141008u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x0400404Cu, 4), 0x84808C88u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004050u, 4), 0x94909C98u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004054u, 4), 0x03000000u & 0x1FF03FF0u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004058u, 4), 0x07C03000u & 0x1FF83FF8u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04000247u, 1), 2);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, DSI_ARM9I_RAM, 4), 0xA3A2A1A0u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM7, DSI_ARM7I_RAM, 4), 0xB3B2B1B0u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, ENTRY9, 4), 0x93929190u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFE012u, 1), 2);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFC012u, 1), 2);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFE1B8u, 4), 7);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFFE12u, 1), 2);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFFA92u, 1), 2);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFFE24u, 4), ENTRY9);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFFC00u, 4), rl_nds_chip_id(m));
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFFC40u, 2), 1);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x02FFFDF0u, 4), 0x13FBFB07u);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x027FFE00u, 4), 0);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x027FFC40u, 2), 0);
    rl_nds_run_free(&r);
}

TEST(nds_run_boots_a_dsi_enhanced_cartridge_in_ds_mode_when_asked)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 2, 0x00000007u, "ds"), 0);
    rl_nds *m = r.m;
    CHECK(!rl_nds_is_dsi(m));
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04004000u, 2), 0);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x027FFE12u, 1), 2);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x027FFC40u, 2), 1);
    CHECK_EQ(rl_nds_read(m, RL_NDS_ARM9, 0x04000247u, 1), 3);
    CHECK(rl_nds_read(m, RL_NDS_ARM9, DSI_ARM9I_RAM, 4) != 0xA3A2A1A0u);
    rl_nds_run_free(&r);
}

TEST(nds_run_checks_ntr_capacity_of_a_dsi_enhanced_cartridge)
{
    static rl_nds_run r;
    static uint8_t image[0x290000];
    CHECK_EQ(init_dsi(&r, 2, 7, "ds"), 0);
    rl_nds_run_free(&r);
    g_prog.rom = image;
    g_prog.rom_len = sizeof image;
    static const struct {
        unsigned cpu;
        uint32_t h, offset, ram, limit;
    } cases[] = {
        {RL_NDS_ARM9, 0x20, 0x8000, 0x02000000, 0x280000},
        {RL_NDS_ARM7, 0x30, 0x8000, 0x02380000, 0x40000},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        uint32_t h = cases[i].h, off = cases[i].offset, ram = cases[i].ram, limit = cases[i].limit;
        memcpy(image, g_dsi_rom, sizeof g_dsi_rom);
        put32(image + h, off);
        put32(image + h + 4, ram);
        put32(image + h + 8, ram);
        put32(image + h + 12, limit);
        image[off + limit - 1] = 0xA5;
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
        CHECK_EQ(rl_nds_read(r.m, cases[i].cpu, ram + limit - 1, 1), 0xA5);
        rl_nds_run_free(&r);
        put32(image + h + 12, limit + 1);
        int rc = rl_nds_run_init(&r, &g_prog);
        if (rc == 0)
            rl_nds_run_free(&r);
        CHECK_EQ(rc, -1);
        image[0x12] = 0;
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
        rl_nds_run_free(&r);
    }
}

TEST(dsi_handover_limits_console_id_to_system_base_tools)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 2, 0x80000007u, "auto"), 0);
    rl_nds_run_free(&r);
    static const struct {
        uint32_t title_high;
        bool allowed;
    } cases[] = {
        {0, false},
        {0x00030004, false},
        {0x00030005, false},
        {0x00030015, true},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        make_dsi_rom(2, 0x80000007u);
        put32(g_dsi_rom + 0x234, cases[i].title_high);
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
        const uint64_t id = 0xA5C31B92D4E6087Full;
        rl_nds_dsi_set_console_id(r.m, id);
        const uint32_t rom = 0x04004000u, port = 0x04004D00u;
        rl_nds_write(r.m, RL_NDS_ARM7, rom, 4, 0);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, rom, 4) & 0x400u, cases[i].allowed ? 0 : 0x400u);
        for (unsigned size = 1; size <= 4; size *= 2) {
            uint32_t mask = UINT32_MAX >> (32 - size * 8);
            for (unsigned off = 0; off < 8; off += size) {
                uint32_t expected = cases[i].allowed ? (uint32_t)(id >> (off * 8)) & mask : 0;
                CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, port + off, size), expected);
                CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, port + off, size), 0);
            }
        }
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, port + 8, 2), 0);
        rl_nds_run_free(&r);
    }
}

TEST(nds_boot_writes_an_empty_device_list_for_a_twl_cart_without_storage_rights)
{
    static rl_nds_run r;
    static uint8_t image[0x1600];
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    memcpy(image, g_dsi_rom, sizeof g_dsi_rom);
    g_prog.rom = image;
    g_prog.rom_len = sizeof image;
    const uint32_t list = DSI_ARM7I_RAM + 0x20;
    put32(image + 0x1D4, list);
    put32(image + 0x1DC, 0x424);
    memset(image + DSI_ARM7I_OFF + 0x1C, 0x5A, 0x408);
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, list - 4, 4), 0x5A5A5A5Au);
    for (uint32_t i = 0; i < 0x400; i += 4)
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, list + i, 4), 0);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, list + 0x400, 4), 0x5A5A5A5Au);
    rl_nds_run_free(&r);
}

TEST(nds_twl_device_list_accepts_private_wram_and_main_ram_aliases)
{
    static rl_nds_run r;
    static uint8_t image[0x1600];
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    memcpy(image, g_dsi_rom, sizeof g_dsi_rom);
    g_prog.rom = image;
    g_prog.rom_len = sizeof image;
    put32(image + 0x1DC, 0x424);
    memset(image + DSI_ARM7I_OFF + 0x1C, 0x5A, 0x408);
    static const uint32_t ram[] = {0x03800000u, DSI_ARM7I_RAM, DSI_ARM7I_RAM};
    static const uint32_t list[] = {0x03800020u, 0x0CE80020u, 0x0DE80020u};
    for (unsigned i = 0; i < sizeof list / sizeof list[0]; i++) {
        put32(image + 0x1D8, ram[i]);
        put32(image + 0x1D4, list[i]);
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, ram[i] + 0x1C, 4), 0x5A5A5A5Au);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, ram[i] + 0x20, 4), 0);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, ram[i] + 0x41C, 4), 0);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, ram[i] + 0x420, 4), 0x5A5A5A5Au);
        rl_nds_run_free(&r);
    }
}

TEST(nds_mode_dsi_hardware_keeps_only_the_documented_arm7_ports)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 2, 7, "ds"), 0);
    rl_nds_run_free(&r);
    const uint32_t sndex = 0x04004700u, gpio = 0x04004C00u;
    static const struct {
        uint8_t unit;
        uint32_t sndex, gpio;
    } cases[] = {{0, 0, 0}, {2, 0x8008, 0xD7}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        make_dsi_rom(cases[i].unit, 7);
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
        CHECK(!rl_nds_is_dsi(r.m));
        rl_nds_write(r.m, RL_NDS_ARM7, sndex, 2, 0x8008);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, gpio, 1), cases[i].gpio);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, sndex, 2), cases[i].sndex);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, gpio, 1), 0);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, sndex, 2), 0);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, 0x04004008u, 4), 0);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, 0x04004D00u, 4), 0);
        rl_nds_run_free(&r);
    }
}

TEST(nds_twl_device_list_rejects_a_destination_outside_supported_ram)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    static const uint32_t invalid[] = {0x04004000u, 0x0380EFFCu, 0x02FFBFFCu, 0x0CFFBFFCu, 0xFFFFFFFCu};
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        put32(g_dsi_rom + 0x1D4, invalid[i]);
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), -1);
    }
}

TEST(nds_twl_device_list_populates_installed_user_titles_with_storage_rights)
{
    static rl_nds_run r;
    static uint8_t image[0x1600];
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    memcpy(image, g_dsi_rom, sizeof g_dsi_rom);
    g_prog.rom = image;
    g_prog.rom_len = sizeof image;
    const uint32_t list = DSI_ARM7I_RAM + 0x20;
    put32(image + 0x1D4, list);
    put32(image + 0x1DC, 0x424);
    put32(image + 0x230, 0x4153594E);
    put32(image + 0x234, 0x00030004);
    memset(image + DSI_ARM7I_OFF + 0x1C, 0x5A, 0x408);
    static const struct {
        uint8_t rights, count;
        uint32_t public_size, private_size, content;
        const char *footer;
        const char *letters;
    } cases[] = {
        {8, 1, 0x4000, 0x8000, 0, "nand:/title/00030004/4153594e/content/00000000.app", "I"},
        {16, 5, 0, 0x8000, 0x42, "nand:/title/00030004/4153594e/content/00000042.app", "ABDFG"},
        {24, 6, 0x4000, 0, 0x10203040, "nand:/title/00030004/4153594e/content/10203040.app", "ABDFHI"},
    };
    static const struct {
        char letter;
        uint8_t flags, access;
        const char *name, *path;
    } records[] = {
        {'A', 0x81, 0, "nand", "/"},
        {'B', 0xA1, 0, "nand2", "/"},
        {'D', 0x11, 4, "shared1", "nand:/shared1"},
        {'F', 0x31, 6, "photo", "nand2:/photo"},
        {'G', 0x09, 6, "dataPrv", "nand:/title/00030004/4153594e/data/private.sav"},
        {'H', 0x09, 6, "dataPub", "nand:/title/00030004/4153594e/data/public.sav"},
        {'I', 0x00, 6, "sdmc", "/"},
    };
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        put32(image + 0x1B4, cases[c].rights);
        put32(image + 0x238, cases[c].public_size);
        put32(image + 0x23C, cases[c].private_size);
        g_prog.dsi_content_id = &cases[c].content;
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, list - 4, 4), 0x5A5A5A5Au);
        CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, list + 0x400, 4), 0x5A5A5A5Au);
        uint8_t expected[0x400] = {0};
        unsigned n = 0;
        for (unsigned i = 0; i < sizeof records / sizeof records[0]; i++) {
            if (!strchr(cases[c].letters, records[i].letter))
                continue;
            uint8_t *p = expected + n++ * 0x54;
            p[0] = (uint8_t)records[i].letter;
            p[1] = records[i].flags;
            p[2] = records[i].access;
            memcpy(p + 4, records[i].name, strlen(records[i].name));
            memcpy(p + 0x14, records[i].path, strlen(records[i].path));
        }
        CHECK_EQ(n, cases[c].count);
        memcpy(expected + 0x3C0, cases[c].footer, strlen(cases[c].footer));
        for (unsigned i = 0; i < sizeof expected; i++)
            CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, list + i, 1), expected[i]);
        rl_nds_run_free(&r);
    }
}

TEST(nds_twl_device_list_refuses_profiles_without_a_documented_footer)
{
    static rl_nds_run r;
    static uint8_t image[0x1600];
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    memcpy(image, g_dsi_rom, sizeof g_dsi_rom);
    g_prog.rom = image;
    g_prog.rom_len = sizeof image;
    put32(image + 0x1D4, DSI_ARM7I_RAM + 0x20);
    put32(image + 0x1DC, 0x424);
    put32(image + 0x1B4, 0x18);
    put32(image + 0x230, 0x4153594E);
    static const uint32_t content = 0x10203040;
    static const struct {
        uint32_t type;
        const uint32_t *id;
    } cases[] = {{0x00030004, NULL}, {0x00030015, &content}, {0x00030017, &content}};
    unsigned rejected = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        put32(image + 0x234, cases[i].type);
        g_prog.dsi_content_id = cases[i].id;
        if (rl_nds_run_init(&r, &g_prog) == -1)
            rejected |= 1u << i;
        else
            rl_nds_run_free(&r);
    }
    CHECK_EQ(rejected, 0x7);
}

TEST(nds_twl_cartridges_with_storage_rights_keep_existing_boot_data)
{
    static rl_nds_run r;
    static uint8_t image[0x1600];
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    memcpy(image, g_dsi_rom, sizeof g_dsi_rom);
    g_prog.rom = image;
    g_prog.rom_len = sizeof image;
    const uint32_t list = DSI_ARM7I_RAM + 0x20;
    put32(image + 0x1DC, 0x424);
    put32(image + 0x234, 0x00030000);
    memset(image + DSI_ARM7I_OFF + 0x1C, 0x5A, 0x408);
    const uint32_t pointers[] = {list, 0x04004000u};
    for (unsigned i = 0; i < sizeof pointers / sizeof pointers[0]; i++) {
        put32(image + 0x1D4, pointers[i]);
        for (unsigned rights = 8; rights <= 0x18; rights += 8) {
            put32(image + 0x1B4, rights);
            CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
            CHECK(rl_nds_is_dsi(r.m));
            for (uint32_t at = list - 4; at <= list + 0x400; at += 4)
                CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, at, 4), 0x5A5A5A5Au);
            rl_nds_run_free(&r);
        }
    }
}

TEST(nds_twl_device_list_leaves_other_title_profiles_untouched)
{
    static rl_nds_run r;
    static uint8_t image[0x1600];
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    memcpy(image, g_dsi_rom, sizeof g_dsi_rom);
    g_prog.rom = image;
    g_prog.rom_len = sizeof image;
    put32(image + 0x1D4, DSI_ARM7I_RAM + 0x20);
    put32(image + 0x1DC, 0x424);
    memset(image + DSI_ARM7I_OFF + 0x20, 0x5A, 0x400);
    image[0x234] = 4;
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, DSI_ARM7I_RAM + 0x20, 4), 0x5A5A5A5Au);
    rl_nds_run_free(&r);
    CHECK_EQ(rl_settings_set("console.mode", "ds"), RL_SETTING_OK);
    image[0x234] = 0;
    image[0x1B4] = 0x18;
    put32(image + 0x1D4, 0x04004000u);
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    CHECK(!rl_nds_is_dsi(r.m));
    rl_nds_run_free(&r);
}
TEST(nds_run_checks_dsi_boot_areas_before_copying_any_binary)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    static const uint32_t invalid[][2] = {
        {0x1C8, 0x02380000u}, {0x1D8, 0x02000000u}, {0x1C8, 0x023FEDFCu}, {0x1D8, 0x02FFBFFCu},
        {0x1C8, 0x0380EFFCu}, {0x1D8, 0xFFFFFFFCu}, {0x24, ENTRY9 + CODE_LEN}, {0x34, ENTRY7 - 4},
    };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        make_dsi_rom(2, 7);
        put32(g_dsi_rom + invalid[i][0], invalid[i][1]);
        CHECK_EQ(rl_nds_run_init(&r, &g_prog), -1);
    }
}

TEST(nds_run_enforces_the_arm7_staging_capacity_even_when_relocated)
{
    static rl_nds_run r;
    static uint8_t image[0x42000];
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    memcpy(image, g_dsi_rom, sizeof g_dsi_rom);
    g_prog.rom = image;
    g_prog.rom_len = sizeof image;
    put32(image + 0x34, 0x02700000u);
    put32(image + 0x38, 0x02700000u);
    put32(image + 0x3C, 0x40001u);
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), -1);
    put32(image + 0x3C, 0x40000u);
    image[0x402FF] = 0x5A;
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, 0x0273FFFFu, 1), 0x5A);
    rl_nds_run_free(&r);
}

TEST(nds_run_relocates_dsi_binaries_to_general_main_and_work_ram)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 2, 7, "auto"), 0);
    rl_nds_run_free(&r);
    put32(g_dsi_rom + 0x1C8, 0x02700000u);
    put32(g_dsi_rom + 0x1D8, 0x03801000u);
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, 0x02700000u, 4), 0xA3A2A1A0u);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, 0x03801000u, 4), 0xB3B2B1B0u);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, ENTRY7, 4), 0x73727170u);
    rl_nds_run_free(&r);
}

TEST(nds_run_takes_scfg_ext7_bits_from_the_header)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 3, 0x80040405u, "dsi"), 0);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, 0x04004008u, 4) & 0x80040407u, 0x80040405u);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM7, 0x04004008u, 4) & 0x13F80000u, 0x13F80000u & 0x93FF0F07u);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, 0x02FFFDF0u, 4), 0x93FFFF05u);
    rl_nds_run_free(&r);
}

TEST(nds_run_refuses_ds_mode_for_a_dsi_exclusive_cartridge)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 3, 7, "ds"), -1);
    CHECK_EQ(init_dsi(&r, 3, 7, "auto"), 0);
    CHECK(rl_nds_is_dsi(r.m));
    rl_nds_run_free(&r);
}

TEST(nds_run_refuses_dsi_mode_for_a_ds_cartridge)
{
    static rl_nds_run r;
    CHECK_EQ(init_dsi(&r, 0, 7, "dsi"), -1);
    CHECK_EQ(init_dsi(&r, 0, 7, "auto"), 0);
    CHECK(!rl_nds_is_dsi(r.m));
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, 0x027FFC40u, 2), 1);
    rl_nds_run_free(&r);
}

TEST(nds_run_entry_with_other_bytes_goes_on_in_the_unit_lifted_from_them)
{
    static rl_nds_run r;
    CHECK_EQ(run_once(&r, 0x55), 0);
    CHECK(T.other_bytes);
    CHECK_EQ(T.static_hits, 0);
    CHECK_EQ(T.overlay_hits, 1);
    CHECK_EQ(r.cpu[RL_NDS_ARM9].stats.variants, 1);
    CHECK_EQ(rl_nds_read(r.m, RL_NDS_ARM9, RESULT, 4), 0x1235u);
    rl_nds_run_free(&r);
}

TEST(nds_direct_call_checks_mode_even_after_an_overlay_cache_hit)
{
    static rl_nds_run r;
    CHECK_EQ(run_once(&r, 0x55), 0);
    rl_ctx *c = r.cpu[RL_NDS_ARM9].c;
    c->t = 0;
    CHECK_EQ(rl_nds_cpu_enter(c, 2, 0), 0);
    CHECK(rl_nds_cpu_entered(c, 2, 0));
    CHECK_EQ(rl_nds_cpu_enter(c, 0, 0), 1);
    CHECK(rl_nds_cpu_variant(c, ENTRY9, 0) == arm9_other);
    c->t = 1;
    CHECK(!rl_nds_cpu_entered(c, 2, 0));
    CHECK_EQ(rl_nds_cpu_enter(c, 2, 0), 1);
    CHECK(rl_nds_cpu_variant(c, ENTRY9, 1) != arm9_other);
    rl_nds_run_free(&r);
}

TEST(nds_thumb_overlay_direct_alias_rejects_identical_arm_bytes)
{
    static rl_nds_run r;
    CHECK_EQ(rl_core_init(&test_guest, rl_arm32_cpu()), 0);
    make_rom(0x90);
    make_program();
    g_fns[2].at |= 1u;
    g_blob9b[0] = g_blob9[0];
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    rl_ctx *c = r.cpu[RL_NDS_ARM9].c;
    c->t = 1;
    CHECK_EQ(rl_nds_cpu_enter(c, 0, 0), 1);
    CHECK(rl_nds_cpu_variant(c, ENTRY9, c->t) == arm9_other);
    CHECK_EQ(rl_nds_cpu_enter(c, 2, 0), 0);
    CHECK(rl_nds_cpu_entered(c, 2, 0));
    c->t = 0;
    CHECK(!rl_nds_cpu_entered(c, 2, 0));
    CHECK_EQ(rl_nds_cpu_enter(c, 2, 0), 1);
    CHECK(rl_nds_cpu_variant(c, ENTRY9, c->t) == arm9_main);
    rl_nds_run_free(&r);
}

static uint64_t cold_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    if (c->pc != ENTRY9 + 4)
        return RL_PENDING;
    T.static_hits++;
    return RL_OK;
}

static uint64_t hot_return(rl_ctx *c, uint8_t *mem)
{
    if (!rl_nds_cpu_entered(c, 2, 0) && rl_nds_cpu_enter(c, 2, 0))
        return rl_nds_cpu_variant(c, ENTRY9 + 4, c->t)(c, mem);
    T.overlay_hits++;
    return RL_OK;
}

TEST(nds_return_with_identical_cmp_but_different_branch_uses_resident_cold_range)
{
    static rl_nds_run r;
    CHECK_EQ(rl_core_init(&test_guest, rl_arm32_cpu()), 0);
    make_rom(0x90);
    make_program();
    memset(&T, 0, sizeof T);

    /* Only one unit has a hot return at BL's successor. The other can
     * resume there through its cold copy. Both start with CMP r0, #0. */
    uint8_t resident[12], other[8];
    put32(resident, 0xeb000010);
    put32(resident + 4, 0xe3500000);
    put32(resident + 8, 0x0a000008);
    put32(other, 0xe3500000);
    put32(other + 4, 0x0a000000);
    put32(g_rom + 0x2c, sizeof resident);
    memcpy(g_rom + 0x200, resident, sizeof resident);
    rl_fn_entry fragment = {ENTRY9 + 4, 0, RL_FN_FRAGMENT, cold_return};
    rl_unit cold = {.fns = &fragment, .fn_count = 1};
    rl_nds_run_bytes run = {ENTRY9, 0, sizeof resident, 0};
    g_nds_units[0].blob = resident;
    g_fns[0].len = sizeof resident;
    g_nds_units[0].cold = &cold;
    g_nds_units[0].runs = &run;
    g_nds_units[0].run_count = 1;
    g_nds_units[2].blob = other;
    g_fns[2] = (rl_nds_fn){ENTRY9 + 4, 0, sizeof other, hot_return};
    CHECK_EQ(rl_nds_run_init(&r, &g_prog), 0);
    rl_nds_arm *arm = &r.cpu[RL_NDS_ARM9];
    rl_ctx *c = arm->c;
    rl_fn resume = arm->table[(ENTRY9 + 4 - arm->lo) >> RL_ARM32_CODE_SHIFT];
    CHECK(resume == hot_return);
    CHECK_EQ(resume(c, NULL), RL_OK);
    CHECK_EQ(T.overlay_hits, 0);
    CHECK_EQ(T.static_hits, 1);
    CHECK_EQ(arm->stats.colds, 1);

    /* Swap only the branch, warm the fast path, then restore it. */
    rl_nds_write(r.m, RL_NDS_ARM9, ENTRY9 + 8, 4, 0x0a000000);
    CHECK_EQ(resume(c, NULL), RL_OK);
    CHECK(rl_nds_cpu_entered(c, 2, 0));
    rl_nds_write(r.m, RL_NDS_ARM9, ENTRY9 + 8, 4, 0x0a000008);
    CHECK(!rl_nds_cpu_entered(c, 2, 0));
    CHECK_EQ(resume(c, NULL), RL_OK);
    CHECK_EQ(T.overlay_hits, 1);
    CHECK_EQ(T.static_hits, 2);
    CHECK_EQ(arm->stats.colds, 2);
    rl_nds_run_free(&r);
}

TEST(nds_run_code_no_unit_holds_stops_the_program)
{
    static rl_nds_run r;
    CHECK_EQ(run_once(&r, 0x33), 1);
    CHECK_EQ(T.exits, 1);
    CHECK_EQ(r.cpu[RL_NDS_ARM9].stats.unfound, 1);
    CHECK_EQ(r.cpu[RL_NDS_ARM9].stopped, 2);
    rl_nds_run_free(&r);
}

#if defined(RL_DEBUG_STUB)
#include <relift/settings.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

/** @brief What the client saw. */
typedef struct nclient {
    int port;
    char threads[1024], r0a[16], r0b[16], r6b[16], pcb[16], mem7[16], io[8], det[8], ioa[80], iob[80];
    bool ok;
} nclient;

static bool nask(int fd, const char *pkt, char *out, size_t n)
{
    char buf[256];
    unsigned sum = 0;
    for (const char *q = pkt; *q; q++)
        sum += (unsigned char)*q;
    int len = snprintf(buf, sizeof buf, "$%s#%02x", pkt, sum & 0xff);
    if (send(fd, buf, (size_t)len, 0) != len)
        return false;
    char ch;
    do {
        if (recv(fd, &ch, 1, 0) != 1)
            return false;
    } while (ch != '$');
    size_t o = 0;
    for (;;) {
        if (recv(fd, &ch, 1, 0) != 1)
            return false;
        if (ch == '#')
            break;
        if (o + 1 < n)
            out[o++] = ch;
    }
    out[o] = 0;
    char cs[2];
    return recv(fd, cs, 2, MSG_WAITALL) == 2 && send(fd, "+", 1, 0) == 1;
}

static void *nclient_run(void *arg)
{
    nclient *s = arg;
    int fd = -1;
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons((uint16_t)s->port) };
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (int i = 0; i < 2000 && __atomic_load_n(&T.progress, __ATOMIC_ACQUIRE) < COUNT_N / 8; i++)
        usleep(1000);
    /* A socket whose connect was refused cannot connect again on macOS, so each try gets its own. */
    bool up = false;
    for (int i = 0; i < 300 && !up; i++) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        up = fd >= 0 && connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0;
        if (!up) {
            if (fd >= 0)
                close(fd);
            usleep(10000);
        }
    }
    char r[2048];
    s->ok = up && nask(fd, "qXfer:threads:read::0,7ff", r, sizeof r);
    snprintf(s->threads, sizeof s->threads, "%s", r);
    s->ok = s->ok && nask(fd, "Hg1", r, sizeof r) && nask(fd, "p0", r, sizeof r);
    snprintf(s->r0a, sizeof s->r0a, "%s", r);
    s->ok = s->ok && nask(fd, "Hg2", r, sizeof r) && nask(fd, "p0", r, sizeof r);
    snprintf(s->r0b, sizeof s->r0b, "%s", r);
    s->ok = s->ok && nask(fd, "p6", r, sizeof r);
    snprintf(s->r6b, sizeof s->r6b, "%s", r);
    s->ok = s->ok && nask(fd, "pf", r, sizeof r);
    snprintf(s->pcb, sizeof s->pcb, "%s", r);
    s->ok = s->ok && nask(fd, "m2380000,4", r, sizeof r);
    snprintf(s->mem7, sizeof s->mem7, "%s", r);
    /* Twice each, while stopped: IPCSYNC/IPCFIFOCNT, the FIFO receive port, IME/IE/IF, VCOUNT/DISPSTAT, timer 0. */
    static const char *const io_pk[] = { "m4000180,8", "m4100000,4", "m4000208,10", "m4000004,4", "m4000100,4" };
    for (int round = 0; round < 2; round++)
        for (int k = 0; k < 5; k++) {
            s->ok = s->ok && nask(fd, io_pk[k], r, sizeof r);
            char *dst = round ? s->iob : s->ioa;
            size_t o = strlen(dst);
            snprintf(dst + o, 80 - o, "%.15s,", r);
        }
    s->ok = s->ok && nask(fd, "Hg1", r, sizeof r) && nask(fd, "m4000180,8", r, sizeof r);
    snprintf(s->io, sizeof s->io, "%.7s", r);
    s->ok = s->ok && nask(fd, "D", r, sizeof r);
    snprintf(s->det, sizeof s->det, "%s", r);
    close(fd);
    return NULL;
}

static uint32_t le32(const char *hex)
{
    unsigned long v = strtoul(hex, NULL, 16);
    return (uint32_t)((v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) | (v << 24));
}

TEST(gdb_server_stops_both_nds_cpus_and_keeps_their_timing)
{
    static rl_nds_run r;
    CHECK_EQ(run_mode(&r, 0x90, true), 0);
    uint64_t ref9 = T.cycles[RL_NDS_ARM9], ref7 = T.cycles[RL_NDS_ARM7];
    CHECK(ref9 > 0 && ref7 > 0);
    rl_nds_run_free(&r);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t sl = sizeof sa;
    CHECK(bind(fd, (struct sockaddr *)&sa, sizeof sa) == 0 && getsockname(fd, (struct sockaddr *)&sa, &sl) == 0);
    close(fd);
    static nclient s;
    s.port = ntohs(sa.sin_port);
    char port[16];
    snprintf(port, sizeof port, "%d", s.port);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("debug.gdb", port), RL_SETTING_OK);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, nclient_run, &s), 0);
    g_await_debugger = true;
    CHECK_EQ(run_mode(&r, 0x90, true), 0);
    g_await_debugger = false;
    pthread_join(th, NULL);
    rl_nds_run_free(&r);
    CHECK(s.ok);
    /* Two threads: the one holding the run stopped at its sync point, the other waiting with its last sync pc. */
    CHECK(strstr(s.threads, "<thread id=\"1\"") != NULL);
    CHECK(strstr(s.threads, "<thread id=\"2\"") != NULL);
    CHECK(strstr(s.threads, "stopped; pc 0x2000004") || strstr(s.threads, "stopped; pc 0x2380004"));
    /* The ARM9 runs ahead (the CPUs agree on order only at shared accesses), so the ARM7 may not have started. */
    CHECK(strstr(s.threads, "pc 0x2380004") || strstr(s.threads, "pc 0x2380000"));
    CHECK(strstr(s.threads, "running") == NULL);
    CHECK(le32(s.r0a) > 0 && le32(s.r0a) < COUNT_N);
    CHECK(le32(s.r0b) < COUNT_N);
    CHECK(le32(s.pcb) == ENTRY7 + 4u || le32(s.pcb) == ENTRY7);
    CHECK(le32(s.r6b) == (le32(s.pcb) == ENTRY7 ? 0u : 0x60u + RL_NDS_ARM7));
    /* The ARM7's map at its entry holds its code (0x70 ...). */
    CHECK(strcmp(s.mem7, "70717273") == 0);
    CHECK(strcmp(s.ioa, s.iob) == 0);
    CHECK(strstr(s.ioa, "E") == NULL);
    CHECK(strlen(s.io) == 7);
    CHECK(strcmp(s.det, "OK") == 0);
    CHECK_EQ(T.cycles[RL_NDS_ARM9], ref9);
    CHECK_EQ(T.cycles[RL_NDS_ARM7], ref7);
}
#endif