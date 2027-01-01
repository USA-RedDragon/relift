/**
 * @file c64main.c
 * @brief The program of a lifted Commodore 64 image: the machine (machine.h)
 * powered on with the user's ROM buffers and bound to the device scheduler
 * and the 6502 layer by cpu.h, started from RESET through the lifted KERNAL.
 * One event a few thousand cycles apart runs the chips up to the clock,
 * presents each VIC-II frame, feeds the SID to the audio output and polls
 * the keyboard and joysticks. A program is injected once the KERNAL has
 * reached the BASIC prompt, as LOAD leaves it, and started by typing RUN or
 * SYS into the keyboard buffer. A transfer to an address with no lifted code
 * in the source the address shows stops with the core's missed-code report
 * and ends the run; nothing is interpreted.
 */
#include "c64main.h"

#include <relift/audio.h>
#include <relift/finish.h>
#include <relift/ports.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"

#define AUDIO_RATE 44100u
#define AUDIO_CHUNK 1024u
#define SCALE 3u
#define POLL_CYCLES 2048u
#define SETTLE_FRAMES 30u
#define PIXELS_MAX (RL_VIC2_FB_WIDTH * RL_VIC2_FB_HEIGHT_PAL)
#define KEYBUF 0x0277u
#define KEYCOUNT 0xC6u
#define KEYBUF_MAX 10u

typedef struct key_def {
    rl_control_decl decl;
    uint8_t col, row;
    uint8_t shift;
} key_def;

#define KEYS(X)                                                                                                        \
    X("del", "key:backspace", 0, 0, 0, "Delete")                                                                       \
    X("return", "key:enter", 0, 1, 0, "Return")                                                                        \
    X("crsr_right", "key:right", 0, 2, 0, "Cursor right")                                                              \
    X("f7", "key:f7", 0, 3, 0, "F7")                                                                                   \
    X("f1", "key:f1", 0, 4, 0, "F1")                                                                                   \
    X("f3", "key:f3", 0, 5, 0, "F3")                                                                                   \
    X("f5", "key:f5", 0, 6, 0, "F5")                                                                                   \
    X("crsr_down", "key:down", 0, 7, 0, "Cursor down")                                                                 \
    X("3", "key:3", 1, 0, 0, "3")                                                                                      \
    X("w", "key:w", 1, 1, 0, "W")                                                                                      \
    X("a", "key:a", 1, 2, 0, "A")                                                                                      \
    X("4", "key:4", 1, 3, 0, "4")                                                                                      \
    X("z", "key:z", 1, 4, 0, "Z")                                                                                      \
    X("s", "key:s", 1, 5, 0, "S")                                                                                      \
    X("e", "key:e", 1, 6, 0, "E")                                                                                      \
    X("left_shift", "key:left_shift", 1, 7, 0, "Left shift")                                                           \
    X("5", "key:5", 2, 0, 0, "5")                                                                                      \
    X("r", "key:r", 2, 1, 0, "R")                                                                                      \
    X("d", "key:d", 2, 2, 0, "D")                                                                                      \
    X("6", "key:6", 2, 3, 0, "6")                                                                                      \
    X("c", "key:c", 2, 4, 0, "C")                                                                                      \
    X("f", "key:f", 2, 5, 0, "F")                                                                                      \
    X("t", "key:t", 2, 6, 0, "T")                                                                                      \
    X("x", "key:x", 2, 7, 0, "X")                                                                                      \
    X("7", "key:7", 3, 0, 0, "7")                                                                                      \
    X("y", "key:y", 3, 1, 0, "Y")                                                                                      \
    X("g", "key:g", 3, 2, 0, "G")                                                                                      \
    X("8", "key:8", 3, 3, 0, "8")                                                                                      \
    X("b", "key:b", 3, 4, 0, "B")                                                                                      \
    X("h", "key:h", 3, 5, 0, "H")                                                                                      \
    X("u", "key:u", 3, 6, 0, "U")                                                                                      \
    X("v", "key:v", 3, 7, 0, "V")                                                                                      \
    X("9", "key:9", 4, 0, 0, "9")                                                                                      \
    X("i", "key:i", 4, 1, 0, "I")                                                                                      \
    X("j", "key:j", 4, 2, 0, "J")                                                                                      \
    X("0", "key:0", 4, 3, 0, "0")                                                                                      \
    X("m", "key:m", 4, 4, 0, "M")                                                                                      \
    X("k", "key:k", 4, 5, 0, "K")                                                                                      \
    X("o", "key:o", 4, 6, 0, "O")                                                                                      \
    X("n", "key:n", 4, 7, 0, "N")                                                                                      \
    X("plus", "key:kp_plus", 5, 0, 0, "Plus")                                                                          \
    X("p", "key:p", 5, 1, 0, "P")                                                                                      \
    X("l", "key:l", 5, 2, 0, "L")                                                                                      \
    X("minus", "key:minus", 5, 3, 0, "Minus")                                                                          \
    X("period", "key:period", 5, 4, 0, "Period")                                                                       \
    X("colon", "key:apostrophe", 5, 5, 0, "Colon")                                                                     \
    X("at", "key:left_bracket", 5, 6, 0, "At")                                                                         \
    X("comma", "key:comma", 5, 7, 0, "Comma")                                                                          \
    X("pound", "key:backslash", 6, 0, 0, "Pound")                                                                      \
    X("asterisk", "key:right_bracket", 6, 1, 0, "Asterisk")                                                            \
    X("semicolon", "key:semicolon", 6, 2, 0, "Semicolon")                                                              \
    X("home", "key:home", 6, 3, 0, "Home")                                                                             \
    X("right_shift", "key:right_shift", 6, 4, 0, "Right shift")                                                        \
    X("equals", "key:equals", 6, 5, 0, "Equals")                                                                       \
    X("up_arrow", "key:insert", 6, 6, 0, "Up arrow")                                                                   \
    X("slash", "key:slash", 6, 7, 0, "Slash")                                                                          \
    X("1", "key:1", 7, 0, 0, "1")                                                                                      \
    X("left_arrow", "key:grave", 7, 1, 0, "Left arrow")                                                                \
    X("ctrl", "key:left_ctrl", 7, 2, 0, "Ctrl")                                                                        \
    X("2", "key:2", 7, 3, 0, "2")                                                                                      \
    X("space", "key:space", 7, 4, 0, "Space")                                                                          \
    X("commodore", "key:left_alt", 7, 5, 0, "Commodore")                                                               \
    X("q", "key:q", 7, 6, 0, "Q")                                                                                      \
    X("run_stop", "key:escape", 7, 7, 0, "Run/Stop")                                                                   \
    X("crsr_up", "key:up", 0, 7, 1, "Cursor up")                                                                       \
    X("crsr_left", "key:left", 0, 2, 1, "Cursor left")

#define KEY_ENTRY(id, binding, c, r, s, label) {{id, RL_CONTROL_BUTTON, binding, label}, c, r, s},

static const key_def g_keys[] = {KEYS(KEY_ENTRY)};
#define KEY_COUNT (sizeof g_keys / sizeof g_keys[0])
#define KEY_RESTORE KEY_COUNT

static rl_control_decl g_key_decls[KEY_COUNT + 1];

static const rl_control_decl g_joy_decls[2][5] = {
    {
        {"up", RL_CONTROL_BUTTON, NULL, "Stick up"},
        {"down", RL_CONTROL_BUTTON, NULL, "Stick down"},
        {"left", RL_CONTROL_BUTTON, NULL, "Stick left"},
        {"right", RL_CONTROL_BUTTON, NULL, "Stick right"},
        {"fire", RL_CONTROL_BUTTON, NULL, "Fire"},
    },
    {
        {"up", RL_CONTROL_BUTTON, "gamepad:dpad_up,gamepad:left_y+,key:kp_8", "Stick up"},
        {"down", RL_CONTROL_BUTTON, "gamepad:dpad_down,gamepad:left_y-,key:kp_2", "Stick down"},
        {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left,gamepad:left_x-,key:kp_4", "Stick left"},
        {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right,gamepad:left_x+,key:kp_6", "Stick right"},
        {"fire", RL_CONTROL_BUTTON, "gamepad:south,key:right_ctrl", "Fire"},
    },
};

static rl_port_decl g_ports[3];

typedef struct host {
    const rl_c64_program *p;
    rl_c64_machine m;
    rl_c64_cpu cpu;
    rl_c64_code *code;
    size_t code_count;
    rl_device dev;
    rl_event ev;
    rl_audio_out *audio;
    rl_window *win;
    rl_control_ref key_ref[KEY_COUNT + 1];
    rl_control_ref joy_ref[2][5];
    uint8_t held_keys[8];
    uint8_t held_joy[2];
    bool held_restore;
    uint64_t frames, seen, stop_frames, hash;
    uint64_t basic_frame;
    bool headless, want_audio, stop, quit, injected, basic_seen;
    const char *dump;
    unsigned width, height;
    uint32_t picture[PIXELS_MAX];
    uint8_t rgb[PIXELS_MAX * 3];
} host;

static host H;

static void ports_setup(void)
{
    for (size_t i = 0; i < KEY_COUNT; i++)
        g_key_decls[i] = g_keys[i].decl;
    g_key_decls[KEY_RESTORE] = (rl_control_decl){"restore", RL_CONTROL_BUTTON, "key:end", "Restore"};
    g_ports[0] = (rl_port_decl){"keyboard", "Commodore 64 keyboard", (uint32_t)(KEY_COUNT + 1), g_key_decls};
    g_ports[1] = (rl_port_decl){"joy1", "Commodore 64 joystick", 5, g_joy_decls[0]};
    g_ports[2] = (rl_port_decl){"joy2", "Commodore 64 joystick", 5, g_joy_decls[1]};
}

static uint64_t picture_hash(const host *h)
{
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < (size_t)h->width * h->height; i++) {
        hash ^= h->picture[i] & 0xFFFFFFu;
        hash *= 1099511628211ull;
    }
    return hash;
}

static void drain_audio(host *h, uint64_t now)
{
    float mono[AUDIO_CHUNK];
    int16_t pcm[2 * AUDIO_CHUNK];
    size_t n;
    while ((n = rl_c64_audio(&h->m, now, mono, AUDIO_CHUNK)) > 0) {
        for (size_t i = 0; i < n; i++) {
            float v = mono[i] * 32767.0f;
            v = v > 32767.0f ? 32767.0f : v < -32768.0f ? -32768.0f : v;
            pcm[2 * i] = pcm[2 * i + 1] = (int16_t)v;
        }
        if (h->audio)
            rl_audio_write(h->audio, pcm, (uint32_t)n);
        if (n < AUDIO_CHUNK)
            break;
    }
}

static void render(host *h)
{
    unsigned w, ht;
    const uint8_t *fb = rl_c64_framebuffer(&h->m, &w, &ht);
    const uint32_t *pal = rl_c64_palette(&h->m);
    h->width = w;
    h->height = ht;
    for (size_t i = 0; i < (size_t)w * ht; i++)
        h->picture[i] = pal[fb[i] & 15u];
}

static void write_dump(const host *h)
{
    unsigned w, ht;
    const uint8_t *fb = rl_c64_framebuffer(&h->m, &w, &ht);
    FILE *f = fopen(h->dump, "wb");
    if (!f) {
        fprintf(stderr, "relift-c64: cannot write %s\n", h->dump);
        return;
    }
    uint8_t head[8] = {(uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24),
                       (uint8_t)ht, (uint8_t)(ht >> 8), (uint8_t)(ht >> 16), (uint8_t)(ht >> 24)};
    bool ok = fwrite(head, sizeof head, 1, f) == 1;
    uint8_t row[RL_VIC2_FB_WIDTH];
    for (unsigned y = 0; ok && y < ht; y++) {
        for (unsigned x = 0; x < w; x++)
            row[x] = fb[(size_t)y * w + x] & 15u;
        ok = fwrite(row, w, 1, f) == 1;
    }
    if (fclose(f) != 0 || !ok)
        fprintf(stderr, "relift-c64: cannot write %s\n", h->dump);
}

static bool poll_inputs(host *h)
{
    uint8_t keys[8] = {0};
    bool shifted_up = false;
    for (size_t i = 0; i < KEY_COUNT; i++) {
        if (rl_ports_read(h->key_ref[i]) < 0.5f)
            continue;
        keys[g_keys[i].col] |= (uint8_t)(1u << g_keys[i].row);
        if (g_keys[i].shift)
            shifted_up = true;
    }
    if (shifted_up)
        keys[1] |= 0x80u;
    bool restore = rl_ports_read(h->key_ref[KEY_RESTORE]) >= 0.5f;
    uint8_t joy[2] = {0, 0};
    for (unsigned j = 0; j < 2; j++)
        for (unsigned b = 0; b < 5; b++)
            if (rl_ports_read(h->joy_ref[j][b]) >= 0.5f)
                joy[j] |= (uint8_t)(1u << b);
    bool changed = restore != h->held_restore || memcmp(keys, h->held_keys, sizeof keys) != 0 ||
                   memcmp(joy, h->held_joy, sizeof joy) != 0;
    if (!changed)
        return false;
    memcpy(h->held_keys, keys, sizeof keys);
    memcpy(h->held_joy, joy, sizeof joy);
    memcpy(h->m.joy, joy, sizeof joy);
    memcpy(h->m.key_col, keys, sizeof keys);
    if (restore != h->held_restore) {
        h->held_restore = restore;
        h->m.restore = restore;
    }
    return true;
}

static bool basic_ready(const host *h)
{
    const uint8_t *r = h->m.ram;
    return r[0x2B] == 0x01 && r[0x2C] == 0x08 && r[0x0800] == 0x00;
}

static void put_word(uint8_t *ram, unsigned at, unsigned v)
{
    ram[at] = (uint8_t)v;
    ram[at + 1] = (uint8_t)(v >> 8);
}

static void type_keys(host *h, const char *text)
{
    size_t n = strlen(text);
    if (n > KEYBUF_MAX)
        n = KEYBUF_MAX;
    memcpy(h->m.ram + KEYBUF, text, n);
    h->m.ram[KEYCOUNT] = (uint8_t)n;
}

static void inject(host *h)
{
    const rl_c64_program *p = h->p;
    h->injected = true;
    if (!p->prg || p->prg_len < 2)
        return;
    unsigned load = (unsigned)p->prg[0] | (unsigned)p->prg[1] << 8;
    size_t n = p->prg_len - 2;
    memcpy(h->m.ram + load, p->prg + 2, n);
    unsigned end = (unsigned)(load + n) & 0xFFFFu;
    put_word(h->m.ram, 0xAE, end);
    char text[16];
    if (load == 0x0801u) {
        put_word(h->m.ram, 0x2D, end);
        put_word(h->m.ram, 0x2F, end);
        put_word(h->m.ram, 0x31, end);
        snprintf(text, sizeof text, "RUN\r");
    } else {
        snprintf(text, sizeof text, "SYS%u\r", load);
    }
    type_keys(h, text);
}

static void frame(host *h, uint64_t now)
{
    render(h);
    drain_audio(h, now);
    if (poll_inputs(h)) {
        rl_c64_update_inputs(&h->m, now);
        rl_sched_break(h->cpu.cpu);
    }
    rl_ports_script_frame(h->frames + 1u);
    h->frames++;
    if (!h->injected) {
        if (!h->basic_seen && basic_ready(h)) {
            h->basic_seen = true;
            h->basic_frame = h->frames;
        }
        if (h->basic_seen && h->frames >= h->basic_frame + SETTLE_FRAMES)
            inject(h);
    }
    if (h->win) {
        for (size_t i = 0; i < (size_t)h->width * h->height; i++) {
            h->rgb[3 * i] = (uint8_t)(h->picture[i] >> 16);
            h->rgb[3 * i + 1] = (uint8_t)(h->picture[i] >> 8);
            h->rgb[3 * i + 2] = (uint8_t)h->picture[i];
        }
        rl_window_present_rgb(h->win, h->rgb, h->width, h->height);
    }
    if (h->stop_frames && h->frames >= h->stop_frames) {
        h->hash = picture_hash(h);
        h->stop = true;
    }
    if (__atomic_load_n(&h->quit, __ATOMIC_ACQUIRE))
        h->stop = true;
}

static void fire(rl_sched *s, rl_event *e, uint64_t when)
{
    host *h = e->opaque;
    rl_c64_run_to(&h->m, when);
    while (!h->stop && h->seen < h->m.frames) {
        h->seen++;
        frame(h, when);
    }
    if (h->stop) {
        (void)rl_pend_exit_process(h->cpu.ctx, 0);
        rl_sched_break(h->cpu.cpu);
        return;
    }
    rl_sched_post(s, &h->ev, when + POLL_CYCLES);
}

static void on_window(void *user, rl_window *w, int event)
{
    (void)w;
    host *h = user;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&h->quit, true, __ATOMIC_RELEASE);
}

static int code_table(host *h)
{
    const rl_c64_program *p = h->p;
    size_t n = 0;
    for (uint32_t u = 0; u < p->banked_count; u++)
        if (p->banked[u].unit)
            n += p->banked[u].unit->fn_count;
    h->code = calloc(n ? n : 1, sizeof *h->code);
    if (!h->code)
        return -1;
    for (uint32_t u = 0; u < p->banked_count; u++) {
        const rl_c64_guest_banked *b = &p->banked[u];
        if (!b->unit)
            continue;
        for (uint32_t i = 0; i < b->unit->fn_count; i++) {
            const rl_fn_entry *f = &b->unit->fns[i];
            if (f->guest_addr > 0xFFFFu || f->guest_addr < b->base)
                continue;
            h->code[h->code_count++] = (rl_c64_code){b->src, (uint32_t)(f->guest_addr - b->base), f->fn};
        }
    }
    return 0;
}

static int start(host *h)
{
    const rl_c64_program *p = h->p;
    rl_c64_config cfg = {.model = p->ntsc ? RL_C64_NTSC : RL_C64_PAL,
                         .sid_rate = (int)AUDIO_RATE,
                         .kernal = p->kernal,
                         .basic = p->basic,
                         .chargen = p->chargen};
    if (!rl_c64_power_on(&h->m, &cfg))
        return -1;
    if (p->has_cart &&
        rl_c64_insert_cart(&h->m, p->cart_type, p->exrom != 0, p->game != 0, p->chips, p->chip_count) !=
            RL_C64_CART_OK) {
        fprintf(stderr, "relift-c64: %s\n", h->m.cart_error);
        return -1;
    }
    if (code_table(h) != 0)
        return -1;
    if (rl_c64_cpu_init(&h->cpu, &h->m, p->units, p->unit_count, h->code, h->code_count) != 0)
        return -1;
    h->dev = (rl_device){.name = "c64-host", .opaque = h, .line = RL_LINE_NONE};
    if (rl_sched_add_device(h->cpu.sched, &h->dev) != 0)
        return -1;
    h->ev = (rl_event){.fire = fire, .dev = &h->dev, .opaque = h};
    ports_setup();
    if (!rl_ports_declare(g_ports, 3))
        return -1;
    for (size_t i = 0; i < KEY_COUNT; i++)
        h->key_ref[i] = rl_ports_find("keyboard", g_keys[i].decl.id);
    h->key_ref[KEY_RESTORE] = rl_ports_find("keyboard", "restore");
    for (unsigned j = 0; j < 2; j++)
        for (unsigned b = 0; b < 5; b++)
            h->joy_ref[j][b] = rl_ports_find(j ? "joy2" : "joy1", g_joy_decls[j][b].id);
    if (h->want_audio && h->win)
        h->audio = rl_audio_open(AUDIO_RATE, 2);
    if (h->audio)
        rl_audio_pause(h->audio, false);
    rl_sched_post(h->cpu.sched, &h->ev, POLL_CYCLES);
    return 0;
}

static int run_body(void *arg)
{
    host *h = arg;
    const rl_window_backend *b = rl_window_backend_current();
    unsigned win_h = h->p->ntsc ? RL_VIC2_FB_HEIGHT_NTSC : RL_VIC2_FB_HEIGHT_PAL;
    if (b && b->present_rgb && !h->headless)
        h->win = rl_window_open_rgb(b, h->p->title && *h->p->title ? h->p->title : "relift", RL_VIC2_FB_WIDTH * SCALE,
                         win_h * SCALE);
    if (start(h) != 0) {
        fprintf(stderr, "relift-c64: the machine did not start\n");
        return 1;
    }
    (void)rl_c64_cpu_run(&h->cpu, RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET);
    rl_pending *pend = &rl_common(h->cpu.ctx)->pend;
    int code = pend->kind == RL_PEND_EXIT_PROCESS ? (int)pend->code : 0;
    if (h->stop_frames && h->frames >= h->stop_frames) {
        if (h->dump)
            write_dump(h);
        printf("frames %llu hash %016llx\n", (unsigned long long)h->frames, (unsigned long long)h->hash);
        fflush(stdout);
    }
    if (h->audio)
        rl_audio_close(h->audio);
    rl_c64_cpu_free(&h->cpu);
    free(h->code);
    if (h->win)
        b->close(h->win);
    return code;
}

int rl_c64_main(const rl_c64_program *p, int argc, char **argv)
{
    if (p->prg) {
        if (p->prg_len < 2) {
            fprintf(stderr, "relift-c64: PRG is missing its load address\n");
            return 1;
        }
        unsigned load = (unsigned)p->prg[0] | (unsigned)p->prg[1] << 8;
        if (p->prg_len - 2 > sizeof H.m.ram - load) {
            fprintf(stderr, "relift-c64: PRG at $%04X runs past $FFFF\n", load);
            return 1;
        }
    }
    memset(&H, 0, sizeof H);
    H.p = p;
    H.want_audio = true;
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            H.headless = true;
        else if (!strcmp(a, "--frames") && i + 1 < argc) {
            char *end = NULL;
            H.stop_frames = strtoull(argv[++i], &end, 10);
            if (!end || *end || !H.stop_frames) {
                fprintf(stderr, "relift-c64: --frames needs a positive number\n");
                return 2;
            }
        } else if (!strcmp(a, "--dump") && i + 1 < argc)
            H.dump = argv[++i];
        else if (!strcmp(a, "--no-audio"))
            H.want_audio = false;
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-c64: unknown option %s\n", a);
            return 2;
        }
    }
    if (H.headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, &H);
    rl_post_set_pixel_art(true);
    int r = rl_window_main(run_body, &H);
    rl_post_set_pixel_art(false);
    rl_window_set_events(NULL, NULL);
    return r;
}
