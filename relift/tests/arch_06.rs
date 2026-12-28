#![cfg(target_os = "linux")]

use std::{fs, path::Path, process::Command};

const SPY: &str = r#"
#include "channel.h"
#include "menu_host.h"
#include <relift/audio.h>
#include <relift/mods.h>
#include <relift/touchpad.h>
#include "cpu.h"
#include "core.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *scenario;
static bool is(const char *s) { return strcmp(scenario, s) == 0; }
static int key_reads;
static rl_ctx ctx;
struct rl_sched_cpu { int unused; };
static rl_sched_cpu cpu;

bool rl_channel_open(void) { puts("open"); return true; }
bool rl_channel_keys(uint32_t *mask)
{
    puts("keys");
    key_reads++;
    if (is("initial-eof") || (is("stop") && key_reads == 2)) {
        puts("eof");
        return false;
    }
    *mask = key_reads == 1 ? 1u : 2u;
    return true;
}
bool rl_channel_video(uint16_t w, uint16_t h, const uint8_t *rgb)
{
    assert(rgb[0] == 0x42);
    printf("video %ux%u\n", (unsigned)w, (unsigned)h);
    if (is("send-failure")) {
        puts("send-failure");
        return false;
    }
    return true;
}
void rl_sched_break(rl_sched_cpu *k) { assert(k == &cpu); puts("break"); }
void rl_process_exit(uint32_t code) { printf("quit %u\n", (unsigned)code); exit((int)code); }
int rl_core_init(const rl_guest_desc *guest, const rl_cpu_desc *desc) { return 0; }

static const rl_mods mods = {0};
int rl_mods_attach(const rl_mods *m, rl_mod_read_fn *read, rl_mod_write_fn *write, void *user)
{
    assert(m == &mods && !read && !write && !user);
    puts("mods");
    return is("mods-failure") ? -1 : 0;
}

struct rl_startup { int unused; };
static rl_startup tx;
rl_startup *rl_startup_begin(void) { return &tx; }
int rl_startup_units(rl_startup *t, const rl_unit *const *u, uint32_t count) { return 0; }
void rl_startup_abort(rl_startup *t) { assert(t == &tx); puts("abort"); }
int rl_startup_commit(rl_startup *t) { assert(t == &tx); puts("commit"); return 0; }
void rl_wasm_input_declare(const rl_port_decl *ports, uint32_t count) {}
void rl_wasm_menu_start(const char *id, const char *name, int argc, char **argv) {}
void rl_wasm_battery_prepare(void) { abort(); }
void rl_wasm_menu_save(void (*save)(void)) {}
bool rl_wasm_menu_frame(void) { return false; }
float rl_wasm_control(const char *id) { return 0; }
uint32_t rl_wasm_pad_bits(const char *const *controls, uint32_t count) { return 0; }
float rl_audio_gain(void) { return 1; }
void rl_audio_scale(const int16_t *in, int16_t *out, uint32_t n, float gain) { abort(); }
bool rl_channel_audio(uint32_t rate, uint16_t channels, const int16_t *samples, size_t frames) { abort(); }
bool rl_channel_timing(uint32_t hz) { abort(); }

#ifdef GBA
const rl_port_decl rl_gba_ports[1], rl_gba_ports_touchpad[1];
const uint32_t rl_gba_ports_count, rl_gba_ports_touchpad_count;
const struct rl_touchpad_guest *rl_gba_touchpad(void) { return NULL; }
void rl_touchpad_declare(const rl_touchpad_guest *g) {}
bool rl_ports_declare(const rl_port_decl *ports, uint32_t count) { return true; }
void rl_ports_bind_defaults(void) {}
int rl_gba_save_read(rl_gba *g, const char *path) { return 0; }
bool rl_gba_save_dirty(const rl_gba *g) { return false; }
int rl_gba_save_write(rl_gba *g, const char *path) { abort(); }
void rl_gba_audio_sync(rl_gba *g, uint64_t until) {}
uint32_t rl_gba_audio_take(rl_gba *g, int16_t *pcm, uint32_t max) { return 0; }
struct rl_gba { int unused; };
static rl_gba machine;
static rl_gba_frame_fn *frame;
static const uint16_t pixels[240 * 160];
const rl_cpu_desc *rl_arm32_cpu(void) { return NULL; }

rl_gba_save_info rl_gba_save_detect(const uint8_t *rom, size_t len) { return (rl_gba_save_info){0}; }
rl_gba *rl_gba_create(const rl_gba_cart *cart) { return &machine; }
int rl_gba_run_init(rl_gba_run *r, rl_gba *g) { r->g = g; r->k = &cpu; return 0; }
void rl_gba_set_frame_hook(rl_gba *g, rl_gba_frame_fn *fn, void *user)
{
    assert(g == &machine);
    frame = fn;
    assert(user == NULL);
    puts("hook");
}
void rl_gba_frame_rgb(const uint16_t *px, uint8_t *rgb) { assert(px == pixels); puts("rgb"); rgb[0] = 0x42; }
void rl_gba_keypad_set(rl_gba *g, uint16_t mask)
{
    assert(g == &machine && mask == (key_reads == 1 ? 1 : 2));
    puts("pad");
}
void rl_gba_run_free(rl_gba_run *r) { puts("free"); }
void rl_gba_destroy(rl_gba *g) { puts("destroy"); }
#define RUN rl_gba_run
#define START rl_gba_run_start
#define FRAME() frame(NULL, pixels, 0)
static int run_main(void) { const rl_gba_program p = {.mods = &mods}; return rl_gba_main(&p, 0, NULL); }
#else
#include "n64main.h"
#include <relift/menu.h>
#include <relift/n64/run.h>
#include <relift/settings.h>
const rl_port_decl rl_n64_ports[1];
const uint32_t rl_n64_ports_count;
int rl_dd_insert(uint32_t disk) { abort(); }
int rl_n64_dd_attach(rl_n64 *m, const uint8_t *ipl, size_t len) { abort(); }
int rl_n64_dd_insert(rl_n64 *m, uint8_t *disk, const uint8_t *errors) { abort(); }
int rl_n64_dd_swap(rl_n64 *m, uint8_t *disk, const uint8_t *errors, uint64_t delay) { abort(); }
bool rl_n64_dd_swapping(const rl_n64 *m) { return false; }
void rl_n64_dd_swap_hook(rl_n64 *m, void (*hook)(void *, rl_n64 *), void *user) { abort(); }
bool rl_n64_dd_dirty(const rl_n64 *m) { return false; }
int rl_n64_dd_save_load(rl_n64 *m, const char *path, uint64_t time) { abort(); }
int rl_n64_dd_save_write(rl_n64 *m, const char *path, uint64_t time) { abort(); }
bool rl_n64_dd_save_name(char *out, size_t size, const char *first, const char *sha) { abort(); }
int rl_n64_run_init_disk(rl_n64_run *r, rl_n64 *m, const rl_n64_dd_boot_copy *copies,
                         uint32_t count, uint32_t entry) { abort(); }
void rl_menu_set_disks(uint32_t (*count)(uint32_t *), void (*insert)(uint32_t))
{
    assert(!count && !insert);
}
const char *rl_setting_str(const char *key) { return NULL; }
void rl_n64_p1_declare(void) {}
bool rl_n64_p1_mouse_sync(rl_n64 *m) { return false; }
void rl_wasm_mouse_mode(bool enabled) { assert(!enabled); }
bool rl_n64_is_pal(const rl_n64 *m) { return false; }
int rl_n64_save_load(rl_n64 *m, const char *base) { return 0; }
bool rl_n64_save_dirty(const rl_n64 *m) { return false; }
int rl_n64_save_write(rl_n64 *m, const char *base) { abort(); }
size_t rl_n64_audio_take(rl_n64 *m, int16_t *pcm, size_t max_frames) { return 0; }
struct rl_n64 { int unused; };
static rl_n64 machine;
static rl_n64_frame_hook *frame;
const rl_cpu_desc *rl_mips_cpu(void) { return NULL; }
rl_n64 *rl_n64_create(const uint8_t *rom, size_t len) { return &machine; }
int rl_n64_code_init(rl_n64 *m, const rl_unit *const *units, uint32_t count,
                     const rl_n64_code *code, uint32_t code_count) { return 0; }
int rl_n64_run_init(rl_n64_run *r, rl_n64 *m, uint32_t cic, uint32_t entry) { r->m = m; r->k = &cpu; return 0; }
int rl_n64_run_rsp(rl_n64_run *r, const rl_rsp_image *const *images, uint32_t count, char *why, size_t n) { return 0; }
void rl_n64_set_frame_hook(rl_n64 *m, rl_n64_frame_hook *fn, void *user)
{
    assert(m == &machine);
    frame = fn;
    assert(user == NULL);
    puts("hook");
}
bool rl_n64_scanout(rl_n64 *m, uint8_t *rgb, size_t cap, uint32_t *w, uint32_t *h)
{
    assert(m == &machine && cap >= 320 * 240);
    puts("scanout");
    if (is("no-scanout"))
        return false;
    *w = 320;
    *h = 240;
    rgb[0] = 0x42;
    return true;
}
void rl_n64_set_pad(rl_n64 *m, unsigned port, uint16_t buttons, int8_t x, int8_t y)
{
    assert(m == &machine && port == 0 && x == 0 && y == 0);
    assert(buttons == (key_reads == 1 ? RL_N64_PAD_A : RL_N64_PAD_B));
    puts("pad");
}
void rl_n64_run_free(rl_n64_run *r) { puts("free"); }
void rl_n64_destroy(rl_n64 *m) { puts("destroy"); }
int rl_wasi_boot(void) { abort(); }
#define RUN rl_n64_run
#define START rl_n64_run_start
#define FRAME() frame(NULL, &machine)
static int run_main(void) { const rl_n64_program p = {.mods = &mods}; return rl_n64_main(&p, 0, NULL); }
#endif

int START(RUN *r)
{
    puts("start");
    puts("check");
    r->check(r->check_user, &ctx);
    puts("frame");
    FRAME();
    puts("frame-return");
    puts("check");
    r->check(r->check_user, &ctx);
    puts("check-return");
    if (is("trap")) {
        puts("trap");
        return RL_PENDING;
    }
    return RL_OK;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    scenario = argv[1];
    return run_main();
}
"#;

fn run(command: &mut Command) -> std::process::Output {
    command
        .output()
        .unwrap_or_else(|err| panic!("{command:?}: {err}"))
}

#[test]
fn scheduled_wasi_frame_stop_and_trap_sequences() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../runtime");
    let work = Path::new(env!("CARGO_TARGET_TMPDIR")).join("arch-06");
    fs::create_dir_all(&work).unwrap();
    let spy = work.join("spy.c");
    relift_cache::write_if_changed(&spy, SPY.as_bytes()).unwrap();

    for (guest, cpu) in [("gba", "arm32"), ("n64", "mips")] {
        let exe = work.join(guest);
        let includes = [
            "core",
            "core/include",
            "cpus/rsp",
            "cpus/rsp/include",
            "host/wasm",
            &format!("cpus/{cpu}"),
            &format!("cpus/{cpu}/include"),
            &format!("guests/{guest}"),
            &format!("guests/{guest}/run"),
            &format!("guests/{guest}/run/include"),
        ];
        let cc = || {
            let mut cc = relift_proc::command("clang");
            cc.args(["-std=gnu11", "-Werror", "-Wno-unknown-attributes"]);
            for dir in includes {
                cc.arg("-I").arg(root.join(dir));
            }
            cc
        };

        let host = work.join("host.o");
        let output = run(cc()
            .arg("-Dmain=wasi_main")
            .arg("-c")
            .arg(root.join(format!("host/wasm/{guest}.c")))
            .arg("-o")
            .arg(&host));
        assert!(
            output.status.success(),
            "{guest}: {}",
            String::from_utf8_lossy(&output.stderr)
        );
        let mut link = cc();
        if guest == "gba" {
            link.arg("-DGBA");
        }
        let output = run(link.arg(&spy).arg(&host).arg("-o").arg(&exe));
        assert!(
            output.status.success(),
            "{guest}: {}",
            String::from_utf8_lossy(&output.stderr)
        );

        let start = "open\nmods\nhook\nkeys\npad\ncommit\nstart\ncheck\nframe\n";
        let video = if guest == "gba" {
            "rgb\nvideo 240x160\n"
        } else {
            "scanout\nvideo 320x240\n"
        };
        let ok = "keys\npad\nframe-return\ncheck\ncheck-return\n";
        let cleanup = "free\ndestroy\n";
        let quit = "break\nframe-return\ncheck\nquit 0\n";
        let mut cases = vec![
            ("frame", 0, format!("{start}{video}{ok}{cleanup}")),
            (
                "initial-eof",
                0,
                format!("open\nmods\nhook\nkeys\neof\nabort\n{cleanup}"),
            ),
            ("mods-failure", 1, format!("open\nmods\nabort\n{cleanup}")),
            ("stop", 0, format!("{start}{video}keys\neof\n{quit}")),
            (
                "send-failure",
                0,
                format!("{start}{video}send-failure\n{quit}"),
            ),
            ("trap", 1, format!("{start}{video}{ok}trap\n{cleanup}")),
        ];
        if guest == "n64" {
            cases.push(("no-scanout", 0, format!("{start}scanout\n{ok}{cleanup}")));
        }
        for (case, status, trace) in cases {
            let output = run(relift_proc::command(&exe).arg(case));
            assert_eq!(
                String::from_utf8_lossy(&output.stdout),
                trace,
                "{guest}/{case}: trace"
            );
            assert_eq!(output.status.code(), Some(status), "{guest}/{case}: status");
        }
    }
}
