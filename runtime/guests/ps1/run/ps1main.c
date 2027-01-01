/** @file ps1main.c
 * @brief Desktop window, input, SPU output and saves for a lifted PS-EXE.
 */
#include "ps1main.h"
#include "ps1run.h"
#include "cards.h"

#include <relift/audio.h>
#include <relift/input.h>
#include <relift/menu.h>
#include <relift/pacing.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <direct.h>
#define make_dir(path) _mkdir(path)
#else
#include <sys/stat.h>
#define make_dir(path) mkdir(path, 0777)
#endif

/* Bit numbers are the digital pad's active-low SIO reply, inverted by SIO itself. */
#define PAD_CONTROLS(X) \
    X(0,  "select",   RL_CONTROL_BUTTON, "back",           ",key:backspace", "Select") \
    X(1,  "l3",       RL_CONTROL_BUTTON, "left_stick",     "", "L3") \
    X(2,  "r3",       RL_CONTROL_BUTTON, "right_stick",    "", "R3") \
    X(3,  "start",    RL_CONTROL_BUTTON, "start",          ",key:enter", "Start") \
    X(4,  "up",       RL_CONTROL_BUTTON, "dpad_up",        ",key:up", "D-pad up") \
    X(5,  "right",    RL_CONTROL_BUTTON, "dpad_right",     ",key:right", "D-pad right") \
    X(6,  "down",     RL_CONTROL_BUTTON, "dpad_down",      ",key:down", "D-pad down") \
    X(7,  "left",     RL_CONTROL_BUTTON, "dpad_left",      ",key:left", "D-pad left") \
    X(8,  "l2",       RL_CONTROL_TRIGGER, "left_trigger",  ",key:1", "L2") \
    X(9,  "r2",       RL_CONTROL_TRIGGER, "right_trigger", ",key:2", "R2") \
    X(10, "l1",       RL_CONTROL_BUTTON, "left_shoulder",  ",key:q", "L1") \
    X(11, "r1",       RL_CONTROL_BUTTON, "right_shoulder", ",key:w", "R1") \
    X(12, "triangle", RL_CONTROL_BUTTON, "north",          ",key:s", "Triangle") \
    X(13, "circle",   RL_CONTROL_BUTTON, "east",           ",key:c", "Circle") \
    X(14, "cross",    RL_CONTROL_BUTTON, "south",          ",key:x", "Cross") \
    X(15, "square",   RL_CONTROL_BUTTON, "west",           ",key:z", "Square")

#define P1(bit, id, kind, pad, key, label) {id, kind, "gamepad:" pad key, label},
#define P2(bit, id, kind, pad, key, label) {id, kind, "gamepad:" pad, label},
#define BIT(bit, id, kind, pad, key, label) bit,
#define ANALOG_CONTROLS(X) \
    X(0, "rx", RL_CONTROL_AXIS, "right_x", "", "Right stick horizontal") \
    X(0, "ry", RL_CONTROL_AXIS, "right_y", "", "Right stick vertical") \
    X(0, "lx", RL_CONTROL_AXIS, "left_x", "", "Left stick horizontal") \
    X(0, "ly", RL_CONTROL_AXIS, "left_y", "", "Left stick vertical") \
    X(0, "analog", RL_CONTROL_BUTTON, "guide", ",key:f6", "Analog mode")
static const rl_control_decl p1[] = {PAD_CONTROLS(P1) ANALOG_CONTROLS(P1)};
static const rl_control_decl p2[] = {PAD_CONTROLS(P2) ANALOG_CONTROLS(P2)};
#undef ANALOG_CONTROLS
static const uint8_t pad_bits[] = {PAD_CONTROLS(BIT)};
#undef BIT
#undef P2
#undef P1
#undef PAD_CONTROLS

enum { PAD_BUTTONS = sizeof pad_bits, RX = PAD_BUTTONS, RY, LX, LY, ANALOG, CONTROLS,
       AUDIO_RATE = 44100, AUDIO_CHUNK = 512, AUDIO_PRIME_NS = 500000000 };
static const rl_port_decl ports[] = {{"p1", "PlayStation DualShock", CONTROLS, p1},
                                    {"p2", "PlayStation DualShock", CONTROLS, p2}};

typedef struct host {
    const rl_ps1_program *p;
    rl_ps1_run run;
    rl_ps1_cards *cards;
    rl_window *win;
    rl_audio_out *out;
    rl_control_ref controls[2][CONTROLS];
    uint64_t frame_limit, audio_prime_until;
    rl_pacing_frame_clock frame_clock;
    bool no_audio, audio_started, analog_down[2];
    atomic_bool quit, save_now;
} host;

static uint8_t stick_byte(float value)
{
    if (value >= -0.05f && value <= 0.05f)
        return 0x80;
    if (value <= -1.0f)
        return 0;
    if (value >= 1.0f)
        return 255;
    return (uint8_t)(128.0f + (value < 0 ? 128.0f : 127.0f) * value + 0.5f);
}

static void sample_pads(host *h)
{
    rl_input_snapshot input;
    rl_input_sample(&input);
    for (unsigned p = 0; p < 2; p++) {
        uint16_t buttons = 0;
        const rl_control_ref *controls = h->controls[p];
        for (unsigned i = 0; i < PAD_BUTTONS; i++)
            if (rl_ports_eval(controls[i], &input) >= 0.5f)
                buttons |= (uint16_t)(1u << pad_bits[i]);
        rl_ps1_set_pad(h->run.m, p, true, buttons);
        rl_ps1_set_pad_sticks(h->run.m, p,
                              stick_byte(rl_ports_eval(controls[RX], &input)),
                              stick_byte(-rl_ports_eval(controls[RY], &input)),
                              stick_byte(rl_ports_eval(controls[LX], &input)),
                              stick_byte(-rl_ports_eval(controls[LY], &input)));
        bool down = rl_ports_eval(controls[ANALOG], &input) >= 0.5f;
        if (down && !h->analog_down[p])
            rl_ps1_pad_analog_button(h->run.m, p);
        h->analog_down[p] = down;
    }
}

static void drain_audio(host *h, bool playing)
{
    if (!h->out)
        return;
    int16_t pcm[2 * AUDIO_CHUNK];
    uint32_t n;
    uint64_t wait = rl_pacing_audio_wait(false, h->out, AUDIO_RATE);
    /* Some devices briefly queue PCM without consuming it when they start.
     * Keep the guest's first PCM intact until the primed queue drains. This
     * wait is bounded, interruptible, and never runs on shutdown. */
    while (playing && wait && h->audio_prime_until && !atomic_load(&h->quit)) {
        uint64_t now = rl_clock_ns();
        if (now >= h->audio_prime_until)
            break;
        uint64_t left = h->audio_prime_until - now;
        rl_sleep_ns(wait < left ? wait : left);
        wait = rl_pacing_audio_wait(false, h->out, AUDIO_RATE);
    }
    /* Outside priming the sink cannot delay the guest or close path. */
    bool full = wait != 0;
    while ((n = rl_ps1_spu_samples(h->run.m, pcm, AUDIO_CHUNK)) != 0) {
        if (full)
            rl_audio_count_drop(h->out, n);
        else
            rl_audio_write(h->out, pcm, n);
    }
    if (playing && !h->audio_started && !atomic_load(&h->quit)) {
        /* Queue the device's lead and the first guest frame before resume. */
        rl_audio_pause(h->out, false);
        h->audio_started = true;
        h->audio_prime_until = rl_clock_ns() + AUDIO_PRIME_NS;
    }
}

static void on_vblank(void *user, uint64_t n)
{
    host *h = user;
    rl_ports_script_frame(n);
    sample_pads(h);
    drain_audio(h, true);
    /* Batch sector writes; the close path always flushes the last partial batch. */
    if (n % 30 == 0 || atomic_exchange(&h->save_now, false))
        rl_ps1_cards_flush(h->cards);
    if (h->win && !atomic_load(&h->quit)) {
        uint64_t numerator;
        uint32_t denominator;
        rl_ps1_video_frame_period_ns(h->run.m, &numerator, &denominator);
        uint64_t wait = rl_pacing_frame_wait_ratio_ns(&h->frame_clock, rl_clock_ns(), numerator, denominator);
        if (wait)
            rl_sleep_ns(wait);
        if (!atomic_load(&h->quit))
            rl_ps1_present(h->win, h->run.m);
    }
    if ((h->frame_limit && n >= h->frame_limit) || atomic_load(&h->quit))
        h->run.stop_requested = true;
}

static void on_window(void *user, rl_window *w, int event)
{
    (void)w;
    host *h = user;
    if (event == RL_WINDOW_CLOSE) {
        atomic_store(&h->quit, true);
        /* The RGB presenter holds the frame while the pause menu is open. */
        rl_menu_dismiss();
    } else if (event == RL_WINDOW_BACKGROUND) {
        atomic_store(&h->save_now, true);
    }
}

static int run_body(void *arg)
{
    host *h = arg;
    rl_thread_bind(h->run.t);
    int status = 1;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb) {
        h->win = rl_window_open_rgb(b, h->p->title && *h->p->title ? h->p->title : "relift PS1", 640, 480);
        if (!h->win)
            goto done;
    }
    if (h->win && !h->no_audio) {
        h->out = rl_audio_open(AUDIO_RATE, 2);
        if (h->out)
            rl_audio_pause(h->out, true);
    }
    rl_ports_script_frame(0);
    sample_pads(h);
    int r = rl_ps1_run_start(&h->run);
    drain_audio(h, false);
    rl_audio_close(h->out);
    if (h->win)
        b->close(h->win);
    const rl_pending *pending = &rl_common(h->run.c)->pend;
    if (r == RL_OK)
        status = 0;
    else if (pending->kind == RL_PEND_EXIT_PROCESS)
        status = (int)pending->code;
done:
    rl_thread_bind(NULL);
    return status;
}

static bool create_parents(char *path)
{
    /* Like the other runners, accept both native Windows and POSIX separators. */
    for (char *p = path + 1; *p; p++) {
        if (*p != '/' && *p != '\\')
            continue;
#if defined(_WIN32)
        if (p == path + 2 && path[1] == ':')
            continue;
#endif
        char sep = *p;
        *p = 0;
        int r = make_dir(path);
        *p = sep;
        if (r != 0 && errno != EEXIST)
            return false;
    }
    return true;
}

static rl_ps1_cards *open_cards(rl_ps1 *m, const char *id, bool no_save)
{
    if (no_save || !id || !*id)
        return rl_ps1_cards_open(m, NULL, NULL);
    if (id[strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")])
        return NULL;
    char user[4096], p1_path[4096], p2_path[4096];
    const char *dir = rl_setting_str("save.dir");
    const char *subdir = "";
    if (!*dir) {
        if (!rl_settings_user_dir(user, sizeof user, rl_settings_app()))
            return NULL;
        dir = user;
        subdir = "/save/ps1";
    }
    int a = snprintf(p1_path, sizeof p1_path, "%s%s/%s/card1.mcr", dir, subdir, id);
    int b = snprintf(p2_path, sizeof p2_path, "%s%s/%s/card2.mcr", dir, subdir, id);
    if (a < 0 || b < 0 || (size_t)a >= sizeof p1_path || (size_t)b >= sizeof p2_path || !create_parents(p1_path))
        return NULL;
    return rl_ps1_cards_open(m, p1_path, p2_path);
}

int rl_ps1_main(const rl_ps1_program *p, int argc, char **argv)
{
    /* Unregistering does not revoke a quit callback already copied by the signal thread. */
    static host h;
    h = (host){.p = p};
    bool headless = false, no_save = false;
    rl_settings_declare_runtime();
    if (!rl_settings_app())
        rl_settings_set_app("relift");
    if (p->id && *p->id)
        rl_settings_set_game(p->id);
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            headless = true;
        else if (!strcmp(a, "--no-audio"))
            h.no_audio = true;
        else if (!strcmp(a, "--no-save"))
            no_save = true;
        else if (!strcmp(a, "--frames")) {
            char *end;
            errno = 0;
            if (++i == argc || *argv[i] < '0' || *argv[i] > '9')
                return 2;
            h.frame_limit = strtoull(argv[i], &end, 10);
            if (errno || *end || !h.frame_limit)
                return 2;
        } else if (!strncmp(a, "--relift-", 9)) {
            if (!strchr(a, '=') && ++i == argc)
                return 2;
        } else {
            fprintf(stderr, "relift-ps1: unknown option %s\n", a);
            return 2;
        }
    }
    static const rl_guest_desc guest = {.name = "ps1", .page_size = 0x1000, .address_bits = 32, .tick_hz = 33868800};
    if (rl_core_init(&guest, rl_r3000a_cpu()) != 0)
        return 1;
    rl_units_reset();
    if (rl_units_register(p->units, p->unit_count) != 0) {
        fprintf(stderr, "relift-ps1: the lifted units do not match this runtime\n");
        return 1;
    }
    if (!rl_ports_declare(ports, 2))
        return 1;
    rl_ports_bind_defaults();
    for (unsigned port = 0; port < 2; port++)
        for (unsigned i = 0; i < CONTROLS; i++)
            h.controls[port][i] = rl_ports_find(ports[port].id, p1[i].id);

    rl_ps1 *m = rl_ps1_create();
    rl_ps1_disc *disc = NULL;
    rl_ps1_exe x;
    int status = 1;
    if (!m || !p->exe || !rl_ps1_load_exe(m, p->exe, p->exe_len, &x)) {
        fprintf(stderr, "relift-ps1: cannot load the PS-EXE\n");
        goto done;
    }
    if (p->disc_path && *p->disc_path) {
        char err[256] = "cannot open disc image";
        disc = rl_ps1_disc_open(p->disc_path, err, sizeof err);
        if (!disc) {
            fprintf(stderr, "relift-ps1: %s\n", err);
            goto done;
        }
        rl_ps1_set_disc(m, disc);
    }
    h.cards = open_cards(m, p->id, no_save);
    if (!h.cards) {
        fprintf(stderr, "relift-ps1: cannot open memory cards (use --no-save for temporary cards)\n");
        goto done;
    }
    if (rl_ps1_run_init(&h.run, m, &x) != 0)
        goto done;
    rl_ps1_set_vblank_hook(m, on_vblank, &h);
    if (headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, &h);
    status = rl_window_main(run_body, &h);
    /* A quit request during atomic replacement must take the graceful path. */
    if (!rl_ps1_cards_flush(h.cards) && !status)
        status = 1;
    rl_window_set_events(NULL, NULL);
done:
    rl_ps1_cards_close(h.cards);
    rl_ps1_run_free(&h.run);
    rl_ps1_destroy(m);
    rl_ps1_disc_close(disc);
    return status;
}
